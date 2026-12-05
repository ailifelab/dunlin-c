#include "dunlin/context_strategy.h"
#include <math.h>
dc_context_sufficiency dc_context_sufficiency_v1(uint64_t input,uint64_t budget,
 double threshold,int automatic){
 if(!budget||!isfinite(threshold)||threshold<.25||threshold>.95||
    (automatic!=0&&automatic!=1))return DC_SUFFICIENCY_INVALID;
 if(input<budget*threshold)return DC_SUFFICIENCY_BELOW_TRIGGER;
 if(input>=budget)return DC_SUFFICIENCY_HARD_LIMIT;
 return automatic?DC_SUFFICIENCY_NEEDS_SELECTION:DC_SUFFICIENCY_WITHIN_HARD_ONLY;
}
