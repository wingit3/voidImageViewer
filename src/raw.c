//
// Copyright 2025 voidtools / David Carpenter
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// 
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//
// RAW decode layer. LibRaw is linked statically with LIBRAW_NODLL.
//

#include <windows.h>
#include <stdlib.h>
#include "raw.h"
#ifndef LIBRAW_NODLL
#define LIBRAW_NODLL
#endif
#include <libraw/libraw.h>

int raw_load_filename(const wchar_t *filename,void *user_data,int (*info_callback)(void *user_data,DWORD frame_count,DWORD wide,DWORD high,int has_alpha),int (*frame_callback)(void *user_data,BYTE *bgra_pixels,UINT wide,UINT high,int delay))
{
	libraw_data_t *raw;
	libraw_processed_image_t *image;
	BYTE *bgra;
	size_t pixel_count;
	int error_code;
	int success;

	if ((!filename) || (!info_callback) || (!frame_callback))
	{
		return 0;
	}

	raw = NULL;
	image = NULL;
	bgra = NULL;
	pixel_count = 0;
	success = 0;

	raw = libraw_init(0);
	if (!raw)
	{
		return 0;
	}

	if (libraw_open_wfile(raw,filename) != LIBRAW_SUCCESS)
	{
		goto cleanup;
	}
	if (libraw_unpack(raw) != LIBRAW_SUCCESS)
	{
		goto cleanup;
	}

	raw->params.output_bps = 8;
	raw->params.output_color = 1;
	raw->params.use_camera_wb = 1;

	if (libraw_dcraw_process(raw) != LIBRAW_SUCCESS)
	{
		goto cleanup;
	}

	error_code = 0;
	image = libraw_dcraw_make_mem_image(raw,&error_code);
	if ((!image) || (error_code != LIBRAW_SUCCESS))
	{
		goto cleanup;
	}
	if ((image->type != LIBRAW_IMAGE_BITMAP) || (image->bits != 8) ||
		((image->colors != 3) && (image->colors != 4)) ||
		(!image->width) || (!image->height))
	{
		goto cleanup;
	}

	pixel_count = (size_t)image->width * (size_t)image->height;
	if ((pixel_count > 0x7fffffffU) || (pixel_count > (0x7fffffffU / 4)) ||
		(pixel_count * image->colors > image->data_size))
	{
		goto cleanup;
	}

	bgra = (BYTE *)malloc(pixel_count * 4);
	if (!bgra)
	{
		goto cleanup;
	}

	{
		size_t i;
		
		for(i=0;i<pixel_count;i++)
		{
			const BYTE *src;
			BYTE *dst;
			
			src = image->data + i * image->colors;
			dst = &bgra[i * 4];
			dst[0] = src[2];
			dst[1] = src[1];
			dst[2] = src[0];
			dst[3] = (image->colors == 4) ? src[3] : 255;
		}
	}

	if (!info_callback(user_data,1,image->width,image->height,(image->colors == 4)))
	{
		goto cleanup;
	}
	success = frame_callback(user_data,bgra,image->width,image->height,0);

cleanup:
	if (image)
	{
		libraw_dcraw_clear_mem(image);
	}
	if (bgra)
	{
		free(bgra);
	}
	if (raw)
	{
		libraw_close(raw);
	}

	return success;
}
