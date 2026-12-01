#include "project_image.h"
#include "dunlin/content_hash.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#ifdef __APPLE__
#include <ImageIO/ImageIO.h>
#include <CoreGraphics/CoreGraphics.h>
#elif defined(DUNLIN_DESKTOP_PIXBUF)
#include <dlfcn.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#endif

dc_image_format dc_image_declared_format(const char *name){
 const char *extension=strrchr(name,'.');
 if(!extension||extension==name)return DC_IMAGE_UNKNOWN;
 if(!strcasecmp(extension,".png"))return DC_IMAGE_PNG;
 if(!strcasecmp(extension,".jpg")||!strcasecmp(extension,".jpeg"))return DC_IMAGE_JPEG;
 if(!strcasecmp(extension,".webp"))return DC_IMAGE_WEBP;
 if(!strcasecmp(extension,".gif"))return DC_IMAGE_GIF;
 return DC_IMAGE_UNKNOWN;
}

dc_image_format dc_image_signature(const unsigned char *data,size_t size){
 static const unsigned char png[]={137,80,78,71,13,10,26,10};
 if(size>=sizeof png&&!memcmp(data,png,sizeof png))return DC_IMAGE_PNG;
 if(size>=3&&data[0]==255&&data[1]==216&&data[2]==255)return DC_IMAGE_JPEG;
 if(size>=12&&!memcmp(data,"RIFF",4)&&!memcmp(data+8,"WEBP",4))return DC_IMAGE_WEBP;
 if(size>=6&&(!memcmp(data,"GIF87a",6)||!memcmp(data,"GIF89a",6)))return DC_IMAGE_GIF;
 return DC_IMAGE_UNKNOWN;
}
dc_image_format dc_image_media_format(const char *mime){
 if(!mime)return DC_IMAGE_UNKNOWN;
 if(!strcmp(mime,"image/png"))return DC_IMAGE_PNG;
 if(!strcmp(mime,"image/jpeg"))return DC_IMAGE_JPEG;
 if(!strcmp(mime,"image/webp"))return DC_IMAGE_WEBP;
 if(!strcmp(mime,"image/gif"))return DC_IMAGE_GIF;
 return DC_IMAGE_UNKNOWN;
}

static uint32_t little(const unsigned char *p,unsigned bytes){
 uint32_t result=0;
 for(unsigned i=0;i<bytes;i++) result|=(uint32_t)p[i]<<(8*i);
 return result;
}

static unsigned be16(const unsigned char *p){return (unsigned)p[0]*256u+p[1];}

static uint32_t be32(const unsigned char *p){
 return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

static int bounded(unsigned w,unsigned h){
 return w&&h&&w<=DL_IMAGE_IMPORT_MAX_DIMENSION&&h<=DL_IMAGE_IMPORT_MAX_DIMENSION&&
        w<=DL_IMAGE_IMPORT_MAX_PIXELS/h;
}

static int jpeg_header(const unsigned char *p,size_t n,dl_image_info *info){
 if(n<11||p[n-2]!=255||p[n-1]!=217)return 0;
 for(size_t i=2;i<n-2;){
  if(p[i++]!=255)return 0;
  while(i<n&&p[i]==255)i++;
  if(n-i<3)return 0;
  unsigned marker=p[i++];
  if(!marker||marker==0xda||marker==0xd9)return 0;
  unsigned length=be16(p+i);
  if(length<2||length>n-i)return 0;
  if(marker>=0xc0&&marker<=0xcf&&marker!=0xc4&&marker!=0xc8&&marker!=0xcc){
   if(length<8)return 0;
   info->height=be16(p+i+3);info->width=be16(p+i+5);
   return 1;
  }
  i+=length;
 }
 return 0;
}

static int skip_blocks(const unsigned char *p,size_t n,size_t *at){
 while(*at<n){
  size_t length=p[(*at)++];
  if(!length)return 1;
  if(length>n-*at)return 0;
  *at+=length;
 }
 return 0;
}

/* Check the entire container's framing, and find the first complete image
 * frame so a native loader never allocates the rest of the animation. */
static int gif_header(const unsigned char *p,size_t n,dl_image_info *info,size_t *first_end){
 if(n<14)return 0;
 unsigned w=little(p+6,2),h=little(p+8,2);
 if(!bounded(w,h))return 0;
 size_t i=13+((p[10]&128u)?3u*(2u<<(p[10]&7u)):0);
 while(i<n){
  unsigned marker=p[i++];
  if(marker==0x3b){
   info->width=w;info->height=h;
   return *first_end&&i==n;
  }
  if(marker==0x21){
   if(i==n)return 0;
   i++;
  }else if(marker==0x2c){
   if(n-i<10)return 0;
   unsigned x=little(p+i,2),y=little(p+i+2,2),fw=little(p+i+4,2),fh=little(p+i+6,2);
   if(!fw||!fh||x>w||y>h||fw>w-x||fh>h-y)return 0;
   unsigned packed=p[i+8];
   i+=9+((packed&128u)?3u*(2u<<(packed&7u)):0);
   if(i>=n||p[i]<2||p[i]>8)return 0;
   i++;
  }else return 0;
  if(!skip_blocks(p,n,&i))return 0;
  if(marker==0x2c&&!*first_end)*first_end=i;
 }
 return 0;
}

/* Keep APNG's default IDAT image, which can be outside the animation. Check
 * discarded chunk framing and CRCs without inflating the unused frames. */
static dl_image_status png_default_image(const unsigned char *p,size_t n,
                                         unsigned char **image,size_t *image_size){
 if(n<33||be32(p+8)!=13||memcmp(p+12,"IHDR",4))return DL_IMAGE_INVALID;
 uint32_t width=be32(p+16),height=be32(p+20),frame_count=0,frames=0,sequence=0;
 int idat=0,idat_end=0,uses_idat=0,frame_data=0;
 size_t kept=8;
 for(size_t i=8;i<n;){
  if(n-i<12)return DL_IMAGE_INVALID;
  uint32_t length=be32(p+i);
  if(length>n-i-12)return DL_IMAGE_INVALID;
  const unsigned char *type=p+i+4,*data=type+4;
  size_t chunk_size=(size_t)length+12;
  int animation=1;
  if(!memcmp(type,"acTL",4)){
   if(frame_count||idat||length!=8||!(frame_count=be32(data)))return DL_IMAGE_INVALID;
  }else if(!memcmp(type,"fcTL",4)){
   if(!frame_count||frames>=frame_count||length!=26||be32(data)!=sequence++||
      (frames&&!frame_data))return DL_IMAGE_INVALID;
   uint32_t w=be32(data+4),h=be32(data+8),x=be32(data+12),y=be32(data+16);
   uses_idat=!idat;
   if(!w||!h||x>width||y>height||w>width-x||h>height-y||data[24]>2||data[25]>1||
      (uses_idat&&(x||y||w!=width||h!=height)))return DL_IMAGE_INVALID;
   ++frames;
   frame_data=0;
  }else if(!memcmp(type,"fdAT",4)){
   if(!idat||!frames||uses_idat||length<4||be32(data)!=sequence++)return DL_IMAGE_INVALID;
   if(length>4)frame_data=1;
  }else{
   animation=0;
  }
  if(!memcmp(type,"IDAT",4)){
   if(idat_end)return DL_IMAGE_INVALID;
   idat=1;
   if(uses_idat&&length)frame_data=1;
  }else if(idat)idat_end=1;
  if(animation){
   if((uint32_t)crc32(0,type,length+4)!=be32(data+length))return DL_IMAGE_INVALID;
   if(!*image){
    *image=malloc(n);
    if(!*image)return DL_IMAGE_NOMEM;
    memcpy(*image,p,i);
   }
  }else{
   if(*image)memcpy(*image+kept,p+i,chunk_size);
   kept+=chunk_size;
  }
  i+=chunk_size;
 }
 if(frame_count&&(frames!=frame_count||!frame_data))return DL_IMAGE_INVALID;
 *image_size=kept;
 return DL_IMAGE_OK;
}

static int webp_raster(const unsigned char *type,const unsigned char *data,uint32_t size,
                      unsigned *w,unsigned *h){
 if(!memcmp(type,"VP8L",4)){
  if(size<5||data[0]!=0x2f)return 0;
  uint32_t dimensions=little(data+1,4);
  *w=1+(dimensions&16383u);*h=1+((dimensions>>14)&16383u);
 }else{
  if(size<10||memcmp(data+3,"\x9d\x01\x2a",3))return 0;
  *w=little(data+6,2)&16383u;*h=little(data+8,2)&16383u;
 }
 return *w&&*h;
}

static int webp_frame(const unsigned char *p,size_t n,unsigned canvas_w,unsigned canvas_h){
 if(n<16)return 0;
 unsigned x=2*little(p,3),y=2*little(p+3,3),w=1+little(p+6,3),h=1+little(p+9,3);
 if(x>canvas_w||y>canvas_h||w>canvas_w-x||h>canvas_h-y)return 0;
 int alpha=0,raster=0;
 for(size_t i=16;i<n;){
  if(n-i<8)return 0;
  uint32_t length=little(p+i+4,4);
  if(length>n-i-8)return 0;
  size_t padded=(size_t)length+(length&1u);
  if(padded>n-i-8)return 0;
  if(!memcmp(p+i,"ALPH",4)){
   if(alpha++||raster||!length)return 0;
  }else if(!memcmp(p+i,"VP8 ",4)||!memcmp(p+i,"VP8L",4)){
   unsigned fw,fh;
   if(raster++||(alpha&&!memcmp(p+i,"VP8L",4))||
      !webp_raster(p+i,p+i+8,length,&fw,&fh)||fw!=w||fh!=h)return 0;
  }
  i+=8+padded;
 }
 return raster==1;
}

static int webp_header(const unsigned char *p,size_t n,dl_image_info *info,int *animated){
 if(n<20||little(p+4,4)!=n-8)return 0;
 unsigned width=0,height=0;
 int extended=0,raster=0,animation=0,frame=0;
 for(size_t i=12;i<n;){
  if(n-i<8)return 0;
  uint32_t size=little(p+i+4,4);
  if(size>n-i-8)return 0;
  size_t padded=(size_t)size+(size&1u);
  if(padded>n-i-8)return 0;
  const unsigned char *chunk=p+i+8;
  if(!memcmp(p+i,"VP8X",4)){
   if(i!=12||size!=10)return 0;
   extended=1;
   *animated=(chunk[0]&2)!=0;
   info->width=1+little(chunk+4,3);info->height=1+little(chunk+7,3);
  }else if(!memcmp(p+i,"VP8L",4)||!memcmp(p+i,"VP8 ",4)){
   if(*animated||raster++||!webp_raster(p+i,chunk,size,&width,&height))return 0;
  }else if(!memcmp(p+i,"ANIM",4)){
   if(!*animated||animation++||size!=6)return 0;
  }else if(!memcmp(p+i,"ANMF",4)){
   if(!animation||!webp_frame(chunk,size,info->width,info->height))return 0;
   frame=1;
  }
  i+=8+padded;
 }
 if(!extended){info->width=width;info->height=height;}
 return *animated?frame:raster==1&&width==info->width&&height==info->height;
}

#ifdef __APPLE__

static dl_image_status normalize(const unsigned char *p,size_t n,dc_image_format format,
                                 const dl_image_info *info,int animated,unsigned char **out,size_t *size){
 (void)format;(void)animated;
 CFDataRef data=CFDataCreateWithBytesNoCopy(NULL,p,(CFIndex)n,kCFAllocatorNull);
 if(!data)return DL_IMAGE_NOMEM;
 CGImageSourceRef source=CGImageSourceCreateWithData(data,NULL);
 CFRelease(data);
 if(!source)return DL_IMAGE_INVALID;
 dl_image_status result=DL_IMAGE_INVALID;
 int maximum=info->width>info->height?(int)info->width:(int)info->height;
 if(maximum>DL_IMAGE_MAX_DIMENSION)maximum=DL_IMAGE_MAX_DIMENSION;
 for(;;){
  CFNumberRef limit=CFNumberCreate(NULL,kCFNumberIntType,&maximum);
  if(!limit){result=DL_IMAGE_NOMEM;break;}
  const void *keys[]={kCGImageSourceCreateThumbnailFromImageAlways,kCGImageSourceCreateThumbnailWithTransform,
                      kCGImageSourceThumbnailMaxPixelSize,kCGImageSourceShouldCacheImmediately};
  const void *values[]={kCFBooleanTrue,kCFBooleanTrue,limit,kCFBooleanTrue};
  CFDictionaryRef options=CFDictionaryCreate(NULL,keys,values,4,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
  CFRelease(limit);
  if(!options){result=DL_IMAGE_NOMEM;break;}
  CGImageRef image=CGImageSourceCreateThumbnailAtIndex(source,0,options);
  CFRelease(options);
  if(!image||CGImageSourceGetStatusAtIndex(source,0)!=kCGImageStatusComplete){
   if(image)CGImageRelease(image);
   break;
  }
  size_t w=CGImageGetWidth(image),h=CGImageGetHeight(image);
  if(!w||!h||w>DL_IMAGE_MAX_DIMENSION||h>DL_IMAGE_MAX_DIMENSION){CGImageRelease(image);break;}
  CGColorSpaceRef space=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef canvas=space?CGBitmapContextCreate(NULL,w,h,8,0,space,kCGImageAlphaPremultipliedLast):NULL;
  if(space)CGColorSpaceRelease(space);
  if(canvas)CGContextDrawImage(canvas,CGRectMake(0,0,w,h),image);
  CGImageRelease(image);
  CGImageRef pixels=canvas?CGBitmapContextCreateImage(canvas):NULL;
  if(canvas)CGContextRelease(canvas);
  if(!pixels){result=DL_IMAGE_NOMEM;break;}
  CFMutableDataRef png=CFDataCreateMutable(NULL,0);
  CGImageDestinationRef writer=png?CGImageDestinationCreateWithData(png,CFSTR("public.png"),1,NULL):NULL;
  if(writer)CGImageDestinationAddImage(writer,pixels,NULL);
  CGImageRelease(pixels);
  int ok=writer&&CGImageDestinationFinalize(writer);
  if(writer)CFRelease(writer);
  CFIndex length=ok?CFDataGetLength(png):0;
  if(length>0&&length<=DL_IMAGE_MAX_BYTES){
   *out=malloc((size_t)length);
   if(*out){memcpy(*out,CFDataGetBytePtr(png),(size_t)length);*size=(size_t)length;result=DL_IMAGE_OK;}
   else result=DL_IMAGE_NOMEM;
  }else if(length>DL_IMAGE_MAX_BYTES)result=DL_IMAGE_LIMIT;
  if(png)CFRelease(png);
  if(length<=DL_IMAGE_MAX_BYTES||maximum<=1)break;
  maximum=maximum*3/4;
  if(maximum<1)maximum=1;
 }
 CFRelease(source);
 return result;
}

#elif defined(DUNLIN_DESKTOP_PIXBUF)

static GdkPixbuf *decode_webp(const unsigned char *data,size_t size,const dl_image_info *info){
 void *lib=dlopen("libwebp.so.7",RTLD_NOW|RTLD_LOCAL);
 if(!lib)lib=dlopen("libwebp.so.6",RTLD_NOW|RTLD_LOCAL);
 if(!lib)return NULL;
 int (*dimensions)(const uint8_t *,size_t,int *,int *)=NULL;
 uint8_t *(*decode)(const uint8_t *,size_t,uint8_t *,size_t,int)=NULL;
 _Static_assert(sizeof dimensions==sizeof(void *)&&sizeof decode==sizeof(void *),"POSIX dynamic function address");
 void *symbol=dlsym(lib,"WebPGetInfo");memcpy(&dimensions,&symbol,sizeof dimensions);
 symbol=dlsym(lib,"WebPDecodeRGBAInto");memcpy(&decode,&symbol,sizeof decode);
 int width=0,height=0;
 GdkPixbuf *image=NULL;
 if(dimensions&&decode&&dimensions(data,size,&width,&height)&&
    width==(int)info->width&&height==(int)info->height){
  image=gdk_pixbuf_new(GDK_COLORSPACE_RGB,TRUE,8,width,height);
  if(image&&!decode(data,size,gdk_pixbuf_get_pixels(image),gdk_pixbuf_get_byte_length(image),gdk_pixbuf_get_rowstride(image))){
   g_object_unref(image);image=NULL;
  }
 }
 dlclose(lib);return image;
}

/* libwebpdemux.so.2's public animation ABI is available on both Ubuntu
 * series. Use the 0x0107 header ABI without requiring dev packages. */
typedef struct WebPAnimDecoder WebPAnimDecoder;
typedef struct WebPAnimDecoderOptions WebPAnimDecoderOptions;
typedef struct WebPData { const uint8_t *bytes;size_t size; } WebPData;
typedef struct WebPAnimInfo {
 uint32_t canvas_width,canvas_height,loop_count,bgcolor,frame_count,pad[4];
} WebPAnimInfo;

static GdkPixbuf *decode_animated_webp(const unsigned char *p,size_t n,const dl_image_info *info){
 void *lib=dlopen("libwebpdemux.so.2",RTLD_NOW|RTLD_LOCAL);
 if(!lib)return NULL;
 WebPAnimDecoder *(*create)(const WebPData *,const WebPAnimDecoderOptions *,int)=NULL;
 int (*get_info)(const WebPAnimDecoder *,WebPAnimInfo *)=NULL;
 int (*next)(WebPAnimDecoder *,uint8_t **,int *)=NULL;
 void (*destroy)(WebPAnimDecoder *)=NULL;
 _Static_assert(sizeof create==sizeof(void *)&&sizeof get_info==sizeof(void *)&&
                sizeof next==sizeof(void *)&&sizeof destroy==sizeof(void *),"POSIX dynamic function address");
 void *symbol=dlsym(lib,"WebPAnimDecoderNewInternal");memcpy(&create,&symbol,sizeof create);
 symbol=dlsym(lib,"WebPAnimDecoderGetInfo");memcpy(&get_info,&symbol,sizeof get_info);
 symbol=dlsym(lib,"WebPAnimDecoderGetNext");memcpy(&next,&symbol,sizeof next);
 symbol=dlsym(lib,"WebPAnimDecoderDelete");memcpy(&destroy,&symbol,sizeof destroy);
 WebPData input={p,n};
 WebPAnimDecoder *decoder=create&&get_info&&next&&destroy?create(&input,NULL,0x0107):NULL;
 GdkPixbuf *image=NULL;
 if(decoder){
  WebPAnimInfo canvas;
  uint8_t *rgba=NULL;
  int timestamp;
  if(get_info(decoder,&canvas)&&canvas.canvas_width==info->width&&canvas.canvas_height==info->height&&
     next(decoder,&rgba,&timestamp)&&rgba){
   image=gdk_pixbuf_new(GDK_COLORSPACE_RGB,TRUE,8,(int)info->width,(int)info->height);
   if(image){
    size_t line=4u*info->width, stride=(size_t)gdk_pixbuf_get_rowstride(image);
    uint8_t *pixels=gdk_pixbuf_get_pixels(image);
    for(unsigned y=0;y<info->height;y++)memcpy(pixels+y*stride,rgba+y*line,line);
   }
  }
  destroy(decoder);
 }
 dlclose(lib);
 return image;
}

typedef struct { unsigned w,h;int accepted; } load_size;
static void prepare_size(GdkPixbufLoader *loader,int w,int h,void *userdata){
 load_size *size=userdata;
 if(w>0&&h>0&&(unsigned)w==size->w&&(unsigned)h==size->h){size->accepted=1;return;}
 size->accepted=0;gdk_pixbuf_loader_set_size(loader,1,1);
}
static GdkPixbuf *decode_pixbuf(const unsigned char *p,size_t n,dc_image_format format,
                                const dl_image_info *info){
 const char *type=format==DC_IMAGE_JPEG?"jpeg":format==DC_IMAGE_GIF?"gif":"png";
 GdkPixbufLoader *loader=gdk_pixbuf_loader_new_with_type(type,NULL);
 if(!loader)return NULL;
 load_size size={info->width,info->height,0};
 g_signal_connect(loader,"size-prepared",G_CALLBACK(prepare_size),&size);
 int written=gdk_pixbuf_loader_write(loader,p,n,NULL);
 int closed=gdk_pixbuf_loader_close(loader,NULL);
 GdkPixbuf *frame=written&&closed&&size.accepted?gdk_pixbuf_loader_get_pixbuf(loader):NULL;
 GdkPixbuf *image=frame?gdk_pixbuf_apply_embedded_orientation(frame):NULL;
 g_object_unref(loader);return image;
}

static dl_image_status normalize(const unsigned char *p,size_t n,dc_image_format format,
                                 const dl_image_info *info,int animated,unsigned char **out,size_t *size){
 GdkPixbuf *input;
 if(format==DC_IMAGE_WEBP)
  input=animated?decode_animated_webp(p,n,info):decode_webp(p,n,info);
 else input=decode_pixbuf(p,n,format,info);
 if(!input)return DL_IMAGE_INVALID;
 int width=gdk_pixbuf_get_width(input),height=gdk_pixbuf_get_height(input);
 if(!bounded((unsigned)width,(unsigned)height)){g_object_unref(input);return DL_IMAGE_LIMIT;}
 int longer=width>height?width:height;
 int maximum=longer>DL_IMAGE_MAX_DIMENSION?DL_IMAGE_MAX_DIMENSION:longer;
 dl_image_status result=DL_IMAGE_INVALID;
 for(;;){
  int w=(width*maximum+longer-1)/longer,h=(height*maximum+longer-1)/longer;
  GdkPixbuf *image=maximum==longer?g_object_ref(input):gdk_pixbuf_scale_simple(input,w,h,GDK_INTERP_BILINEAR);
  if(!image){result=DL_IMAGE_NOMEM;break;}
  gchar *encoded=NULL;gsize length=0;
  int ok=gdk_pixbuf_save_to_buffer(image,&encoded,&length,"png",NULL,NULL);
  g_object_unref(image);
  if(ok&&length&&length<=DL_IMAGE_MAX_BYTES){
   *out=malloc(length);
   if(*out){memcpy(*out,encoded,length);*size=length;result=DL_IMAGE_OK;}
   else result=DL_IMAGE_NOMEM;
  }else if(ok&&length>DL_IMAGE_MAX_BYTES)result=DL_IMAGE_LIMIT;
  g_free(encoded);
  if(!ok||length<=DL_IMAGE_MAX_BYTES||maximum<=1)break;
  maximum=maximum*3/4;
  if(maximum<1)maximum=1;
 }
 g_object_unref(input);return result;
}

#else
static dl_image_status normalize(const unsigned char *p,size_t n,dc_image_format format,
                                 const dl_image_info *info,int animated,unsigned char **out,size_t *size){
 (void)p;(void)n;(void)format;(void)info;(void)animated;(void)out;(void)size;
 return DL_IMAGE_INVALID;
}
#endif

dl_image_status dc_project_image_prepare(dc_image_format format,unsigned char **bytes,size_t *size,
                                         dc_project_image_source *source){
 static const char *types[]={NULL,"image/png","image/jpeg","image/webp","image/gif"};
 if(!source)return DL_IMAGE_INVALID;
 *source=(dc_project_image_source){0};
 if(!bytes||!*bytes||!size||!*size||format<=DC_IMAGE_UNKNOWN||format>DC_IMAGE_GIF||
    dc_image_signature(*bytes,*size)!=format)return DL_IMAGE_INVALID;
 if(*size>DL_IMAGE_IMPORT_MAX_BYTES)return DL_IMAGE_LIMIT;
 dl_image_info *info=&source->info;
 source->mime=types[format];
 size_t gif_first_end=0;
 int animated_webp=0;
 const unsigned char *input=*bytes;size_t input_size=*size;
 unsigned char *first_frame=NULL;
 if(format==DC_IMAGE_PNG){
  dl_image_status status=dl_png_inspect_import(*bytes,*size,info);
  if(status==DL_IMAGE_INVALID){
   status=png_default_image(*bytes,*size,&first_frame,&input_size);
   if(status!=DL_IMAGE_OK||!first_frame){
    free(first_frame);
    return status==DL_IMAGE_OK?DL_IMAGE_INVALID:status;
   }
   input=first_frame;
   status=dl_png_inspect_import(input,input_size,info);
   if(status!=DL_IMAGE_OK){free(first_frame);return status;}
   info->bytes=*size;dc_sha256(*bytes,*size,info->sha256);
  }
  if(status!=DL_IMAGE_OK)return status;
  if(!first_frame&&*size<=DL_IMAGE_MAX_BYTES&&info->width<=DL_IMAGE_MAX_DIMENSION&&info->height<=DL_IMAGE_MAX_DIMENSION)
   return DL_IMAGE_OK;
 }else{
  int header=format==DC_IMAGE_JPEG?jpeg_header(*bytes,*size,info):
             format==DC_IMAGE_GIF?gif_header(*bytes,*size,info,&gif_first_end):
             webp_header(*bytes,*size,info,&animated_webp);
  if(!header)return DL_IMAGE_INVALID;
  if(!bounded(info->width,info->height))return DL_IMAGE_LIMIT;
  info->bytes=*size;dc_sha256(*bytes,*size,info->sha256);
 }
 if(gif_first_end&&gif_first_end<*size-1){
  first_frame=malloc(gif_first_end+1);
  if(!first_frame)return DL_IMAGE_NOMEM;
  memcpy(first_frame,*bytes,gif_first_end);first_frame[gif_first_end]=0x3b;
  input=first_frame;input_size=gif_first_end+1;
 }
 unsigned char *png=NULL;size_t png_size=0;
 dl_image_status status=normalize(input,input_size,format,info,animated_webp,&png,&png_size);
 free(first_frame);
 if(status!=DL_IMAGE_OK){free(png);return status;}
 free(*bytes);*bytes=png;*size=png_size;source->normalized=1;
 return DL_IMAGE_OK;
}
