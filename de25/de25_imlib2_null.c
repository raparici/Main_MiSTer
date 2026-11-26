/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* A no-op Imlib2 for the DE25-Nano build: no wallpaper; screenshots use scaler.cpp's own writer. */

#include <stddef.h>
#include "../lib/imlib2/Imlib2.h"

static void set_error(Imlib_Load_Error *error_return, Imlib_Load_Error error)
{
	if (error_return) *error_return = error;
}

/* loading / saving */
Imlib_Image imlib_load_image_with_error_return(const char *file, Imlib_Load_Error *error_return)
{
	(void)file;
	set_error(error_return, IMLIB_LOAD_ERROR_UNKNOWN);
	return NULL;
}

void imlib_save_image_with_error_return(const char *filename, Imlib_Load_Error *error_return)
{
	(void)filename;
	set_error(error_return, IMLIB_LOAD_ERROR_UNKNOWN);
}

/* creation */
Imlib_Image imlib_create_image(int width, int height)
{
	(void)width; (void)height;
	return NULL;
}

Imlib_Image imlib_create_image_using_data(int width, int height, DATA32 *data)
{
	(void)width; (void)height; (void)data;
	return NULL;
}

Imlib_Image imlib_create_cropped_scaled_image(int source_x, int source_y, int source_width, int source_height,
                                              int destination_width, int destination_height)
{
	(void)source_x; (void)source_y; (void)source_width; (void)source_height;
	(void)destination_width; (void)destination_height;
	return NULL;
}

/* context */
void imlib_context_set_image(Imlib_Image image) { (void)image; }
void imlib_context_set_anti_alias(char anti_alias) { (void)anti_alias; }
void imlib_context_set_dither(char dither) { (void)dither; }
void imlib_context_set_blend(char blend) { (void)blend; }
void imlib_context_set_color(int red, int green, int blue, int alpha) { (void)red; (void)green; (void)blue; (void)alpha; }

/* the current image (there never is one) */
void imlib_free_image(void) {}
void imlib_free_image_and_decache(void) {}
int imlib_image_get_width(void) { return 0; }
int imlib_image_get_height(void) { return 0; }
DATA32 *imlib_image_get_data(void) { return NULL; }
void imlib_image_set_has_alpha(char has_alpha) { (void)has_alpha; }
void imlib_image_orientate(int orientation) { (void)orientation; }
void imlib_image_fill_ellipse(int xc, int yc, int a, int b) { (void)xc; (void)yc; (void)a; (void)b; }

void imlib_blend_image_onto_image(Imlib_Image source_image, char merge_alpha,
                                  int source_x, int source_y, int source_width, int source_height,
                                  int destination_x, int destination_y, int destination_width, int destination_height)
{
	(void)source_image; (void)merge_alpha;
	(void)source_x; (void)source_y; (void)source_width; (void)source_height;
	(void)destination_x; (void)destination_y; (void)destination_width; (void)destination_height;
}
