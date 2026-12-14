/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <X11/Xlib.h>

/* The window Window Maker framed the dock-app's icon in, or None where
 * nothing reparents it: no window manager, or wlmaker's Xwayland, whose
 * tile menu is the compositor's own. The dock-app forwards its drags there
 * and the menu offers Window Maker's options only then. */
static inline Window
cc_wm_frame(Display *dpy, Window icon, Window *root)
{
    Window parent = None, *kids = NULL;
    unsigned n = 0;
    if (!XQueryTree(dpy, icon, root, &parent, &kids, &n))
        return None;
    if (kids)
        XFree(kids);
    return parent == *root ? None : parent;
}
