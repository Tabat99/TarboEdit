/*
 * Native profile editor and generated GtkSourceView file lifecycle. The
 * output directory is private to TarboEdit.
 */

#ifndef TARBOEDIT_PROFILE_H
#define TARBOEDIT_PROFILE_H

#include <gtk/gtk.h>

#define PROFILE_PREFIX "tarbo-profile-"
#define APPEARANCE_LIGHT "tarbo-appearance-light"
#define APPEARANCE_DARK "tarbo-appearance-dark"

/* Run the profile editor and return whether a profile was successfully saved. */
gboolean profile_edit(GtkWindow *parent, const char *config_dir);
/* Validate installed profiles and regenerate their language and style XML. */
void profile_generate_all(const char *config_dir, const char *output_dir);
/* Remove old files from the private directory used for generated profiles. */
void profile_remove_generated(const char *output_dir);

#endif
