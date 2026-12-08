#ifndef EDITROOM_UPDATE_UI_H
#define EDITROOM_UPDATE_UI_H

#include <gtk/gtk.h>

typedef GtkWindow *(*ErUpdateParent)(GtkApplication *app);

void er_update_ui_install(GtkApplication *app, const char *preferences_path, ErUpdateParent parent);
void er_update_ui_add_menu(GMenu *menu);

#endif
