"""Owned external GTK URI source, no desktop file manager or user files."""
import sys,pathlib,gi
gi.require_version('Gtk','3.0');from gi.repository import Gtk,Gdk
window=Gtk.Window(title='Dunlin owned multi-file source');window.set_default_size(280,150);window.move(1450,80)
box=Gtk.EventBox();box.add(Gtk.Label(label='Drag owned files'));window.add(box)
box.drag_source_set(Gdk.ModifierType.BUTTON1_MASK,[Gtk.TargetEntry.new('text/uri-list',0,1)],Gdk.DragAction.COPY)
def data(widget,context,selection,info,time):
 print('OWNED_DRAG_DATA_GET',flush=True);selection.set_uris([pathlib.Path(p).as_uri() for p in sys.argv[1:]])
box.connect('drag-begin',lambda *a:print('OWNED_DRAG_BEGIN',flush=True))
box.connect('drag-data-get',data);window.connect('destroy',Gtk.main_quit);window.show_all();Gtk.main()
