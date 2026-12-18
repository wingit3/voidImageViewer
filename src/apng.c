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
// APNG decode layer. libpng intentionally leaves acTL/fcTL/fdAT as unknown
// chunks, so this file parses those chunks and rebuilds every animation frame
// as a regular PNG before passing it to libpng's simplified read API.

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apng.h"
#include "png.h"
#include "zlib.h"

#define _APNG_MAX_FRAMES 100000
#define _APNG_CHUNK(a,b,c,d) (((DWORD)(a) << 24) | ((DWORD)(b) << 16) | ((DWORD)(c) << 8) | (DWORD)(d))

typedef struct _apng_chunk_s
{
	DWORD type;
	BYTE *data; // points into the original file buffer
	DWORD size;
	struct _apng_chunk_s *next;
}_apng_chunk_t;

typedef struct _apng_data_chunk_s
{
	BYTE *data; // points into the original file buffer
	DWORD size;
	int fdat;
	struct _apng_data_chunk_s *next;
}_apng_data_chunk_t;

typedef struct _apng_frame_s
{
	DWORD wide;
	DWORD high;
	DWORD x;
	DWORD y;
	DWORD delay_num;
	DWORD delay_den;
	BYTE dispose;
	BYTE blend;
	_apng_data_chunk_t *data;
	_apng_data_chunk_t *data_tail;
}_apng_frame_t;

typedef struct _apng_buffer_s
{
	BYTE *data;
	size_t size;
	size_t allocated;
}_apng_buffer_t;

static WORD _apng_be16(const BYTE *p)
{
	return (WORD)(((WORD)p[0] << 8) | (WORD)p[1]);
}

static DWORD _apng_be32(const BYTE *p)
{
	return ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | (DWORD)p[3];
}

static void _apng_put_be32(BYTE *p,DWORD value)
{
	p[0] = (BYTE)(value >> 24);
	p[1] = (BYTE)(value >> 16);
	p[2] = (BYTE)(value >> 8);
	p[3] = (BYTE)value;
}

static size_t _apng_rgba_size(DWORD wide,DWORD high)
{
	size_t row;

	if ((!wide) || (!high) || (wide > 0x7fffffffU) || (high > 0x7fffffffU))
	{
		return 0;
	}
	if ((size_t)wide > ((size_t)-1) / 4)
	{
		return 0;
	}
	row = (size_t)wide * 4;
	if ((size_t)high > ((size_t)-1) / row)
	{
		return 0;
	}
	return row * (size_t)high;
}

static int _apng_append(_apng_buffer_t *buffer,const void *data,size_t size)
{
	if (!size)
	{
		return 1;
	}
	if ((buffer->size > ((size_t)-1) - size))
	{
		return 0;
	}
	if ((buffer->size + size) > buffer->allocated)
	{
		size_t new_allocated;
		BYTE *new_data;
		
		new_allocated = buffer->allocated ? buffer->allocated : 4096;
		while((buffer->size + size) > new_allocated)
		{
			if (new_allocated > ((size_t)-1) / 2)
			{
				new_allocated = buffer->size + size;
				break;
			}
			new_allocated *= 2;
		}
		
		new_data = (BYTE *)realloc(buffer->data,new_allocated);
		if (!new_data)
		{
			return 0;
		}
		buffer->data = new_data;
		buffer->allocated = new_allocated;
	}
	
	memcpy(buffer->data + buffer->size,data,size);
	buffer->size += size;
	return 1;
}

static int _apng_append_chunk(_apng_buffer_t *buffer,DWORD type,const BYTE *data,DWORD size)
{
	BYTE header[8];
	BYTE footer[4];
	uLong crc;
	
	_apng_put_be32(header,size);
	_apng_put_be32(header + 4,type);
	crc = crc32(0L,Z_NULL,0);
	crc = crc32(crc,header + 4,4);
	if (size)
	{
		crc = crc32(crc,data,size);
	}
	_apng_put_be32(footer,(DWORD)crc);
	
	return _apng_append(buffer,header,8) &&
		_apng_append(buffer,data,size) &&
		_apng_append(buffer,footer,4);
}

static void _apng_free_chunks(_apng_chunk_t *chunk)
{
	while(chunk)
	{
		_apng_chunk_t *next;
		
		next = chunk->next;
		free(chunk);
		chunk = next;
	}
}

static _apng_chunk_t *_apng_find_chunk(_apng_chunk_t *chunk,DWORD type)
{
	while(chunk)
	{
		if (chunk->type == type)
		{
			return chunk;
		}
		chunk = chunk->next;
	}
	return NULL;
}

static int _apng_add_frame_data(_apng_frame_t *frame,BYTE *data,DWORD size,int fdat)
{
	_apng_data_chunk_t *chunk;
	
	chunk = (_apng_data_chunk_t *)malloc(sizeof(_apng_data_chunk_t));
	if (!chunk)
	{
		return 0;
	}
	chunk->data = data;
	chunk->size = size;
	chunk->fdat = fdat;
	chunk->next = NULL;
	
	if (frame->data_tail)
	{
		frame->data_tail->next = chunk;
	}
	else
	{
		frame->data = chunk;
	}
	frame->data_tail = chunk;
	return 1;
}

static void _apng_free_frame_data(_apng_frame_t *frame)
{
	_apng_data_chunk_t *chunk;
	
	chunk = frame->data;
	while(chunk)
	{
		_apng_data_chunk_t *next;
		
		next = chunk->next;
		free(chunk);
		chunk = next;
	}
	frame->data = NULL;
	frame->data_tail = NULL;
}

static int _apng_push_frame(_apng_frame_t **frames,DWORD *count,DWORD *allocated,_apng_frame_t *frame)
{
	if (*count == *allocated)
	{
		DWORD new_allocated;
		_apng_frame_t *new_frames;
		
		if (*allocated > (_APNG_MAX_FRAMES / 2))
		{
			new_allocated = _APNG_MAX_FRAMES;
		}
		else
		{
			new_allocated = *allocated ? *allocated * 2 : 8;
		}
		if (new_allocated <= *allocated)
		{
			return 0;
		}
		new_frames = (_apng_frame_t *)realloc(*frames,(size_t)new_allocated * sizeof(_apng_frame_t));
		if (!new_frames)
		{
			return 0;
		}
		*frames = new_frames;
		*allocated = new_allocated;
	}
	(*frames)[*count] = *frame;
	(*count)++;
	return 1;
}

static int _apng_build_frame_png(DWORD frame_wide,DWORD frame_high,BYTE bit_depth,BYTE color_type,BYTE compression,BYTE filter,BYTE interlace,_apng_chunk_t *chunks,_apng_frame_t *frame,_apng_buffer_t *out)
{
	static const BYTE png_signature[8] = {137,80,78,71,13,10,26,10};
	BYTE ihdr[13];
	_apng_chunk_t *chunk;
	_apng_data_chunk_t *data_chunk;
	
	out->data = NULL;
	out->size = 0;
	out->allocated = 0;
	
	if (!_apng_append(out,png_signature,8))
	{
		return 0;
	}
	
	_apng_put_be32(ihdr,frame_wide);
	_apng_put_be32(ihdr + 4,frame_high);
	ihdr[8] = bit_depth;
	ihdr[9] = color_type;
	ihdr[10] = compression;
	ihdr[11] = filter;
	ihdr[12] = interlace;
	if (!_apng_append_chunk(out,_APNG_CHUNK('I','H','D','R'),ihdr,13))
	{
		return 0;
	}
	
	// Palette and transparency chunks must be shared with every frame. They
	// always appear before the image data in a valid PNG stream.
	for(chunk=chunks;chunk;chunk=chunk->next)
	{
		if ((chunk->type == _APNG_CHUNK('I','D','A','T')) || (chunk->type == _APNG_CHUNK('f','d','A','T')))
		{
			break;
		}
		if ((chunk->type == _APNG_CHUNK('P','L','T','E')) || (chunk->type == _APNG_CHUNK('t','R','N','S')))
		{
			if (!_apng_append_chunk(out,chunk->type,chunk->data,chunk->size))
			{
				return 0;
			}
		}
	}
	
	for(data_chunk=frame->data;data_chunk;data_chunk=data_chunk->next)
	{
		BYTE *data;
		DWORD size;
		
		data = data_chunk->data;
		size = data_chunk->size;
		if (data_chunk->fdat)
		{
			// fdAT data starts with a four-byte sequence number.
			if (size <= 4)
			{
				continue;
			}
			data += 4;
			size -= 4;
		}
		if (!_apng_append_chunk(out,_APNG_CHUNK('I','D','A','T'),data,size))
		{
			return 0;
		}
	}
	
	return _apng_append_chunk(out,_APNG_CHUNK('I','E','N','D'),NULL,0);
}

static int _apng_read_frame(const _apng_buffer_t *png_buffer,BYTE **out_pixels,DWORD *out_wide,DWORD *out_high)
{
	png_image image;
	BYTE *pixels;
	size_t size;
	
	memset(&image,0,sizeof(image));
	image.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_memory(&image,png_buffer->data,png_buffer->size))
	{
		return 0;
	}
	
	pixels = NULL;
	image.format = PNG_FORMAT_RGBA;
	size = _apng_rgba_size(image.width,image.height);
	if (size)
	{
		pixels = (BYTE *)malloc(size);
	}
	if (!pixels)
	{
		png_image_free(&image);
		return 0;
	}
	
	if (!png_image_finish_read(&image,NULL,pixels,0,NULL))
	{
		free(pixels);
		png_image_free(&image);
		return 0;
	}
	
	*out_pixels = pixels;
	*out_wide = image.width;
	*out_high = image.height;
	png_image_free(&image);
	return 1;
}

static int _apng_in_rect(DWORD canvas_wide,DWORD canvas_high,DWORD x,DWORD y,DWORD wide,DWORD high)
{
	return (x <= canvas_wide) && (wide <= canvas_wide - x) &&
		(y <= canvas_high) && (high <= canvas_high - y);
}

static void _apng_clear_rect(BYTE *canvas,DWORD canvas_wide,DWORD x,DWORD y,DWORD wide,DWORD high)
{
	DWORD row;
	
	for(row=0;row<high;row++)
	{
		memset(canvas + ((size_t)(y + row) * canvas_wide + x) * 4,0,(size_t)wide * 4);
	}
}

static void _apng_copy_region(BYTE *dst,DWORD dst_wide,DWORD dst_x,DWORD dst_y,const BYTE *src,DWORD src_wide,DWORD src_x,DWORD src_y,DWORD wide,DWORD high)
{
	DWORD row;
	
	for(row=0;row<high;row++)
	{
		memcpy(dst + ((size_t)(dst_y + row) * dst_wide + dst_x) * 4,
			src + ((size_t)(src_y + row) * src_wide + src_x) * 4,
			(size_t)wide * 4);
	}
}

static void _apng_blend_rect(BYTE *canvas,DWORD canvas_wide,const BYTE *frame,DWORD x,DWORD y,DWORD wide,DWORD high,BYTE blend)
{
	DWORD row;
	DWORD col;
	
	for(row=0;row<high;row++)
	{
		BYTE *dst;
		const BYTE *src;
		
		dst = canvas + ((size_t)(y + row) * canvas_wide + x) * 4;
		src = frame + (size_t)row * wide * 4;
		
		if (blend == 0) // source
		{
			memcpy(dst,src,(size_t)wide * 4);
			continue;
		}
		
		// blend == 1, source-over in straight alpha
		for(col=0;col<wide;col++)
		{
			int sa;
			int da;
			int oa;
			
			sa = src[3];
			da = dst[3];
			if (!sa)
			{
				src += 4;
				dst += 4;
				continue;
			}
			
			oa = sa + (da * (255 - sa)) / 255;
			if (!oa)
			{
				dst[0] = 0;
				dst[1] = 0;
				dst[2] = 0;
				dst[3] = 0;
			}
			else
			{
				int r;
				int g;
				int b;
				
				r = (src[0] * sa + (dst[0] * da * (255 - sa)) / 255) / oa;
				g = (src[1] * sa + (dst[1] * da * (255 - sa)) / 255) / oa;
				b = (src[2] * sa + (dst[2] * da * (255 - sa)) / 255) / oa;
				
				dst[0] = (BYTE)((r > 255) ? 255 : r);
				dst[1] = (BYTE)((g > 255) ? 255 : g);
				dst[2] = (BYTE)((b > 255) ? 255 : b);
				dst[3] = (BYTE)((oa > 255) ? 255 : oa);
			}
			
			src += 4;
			dst += 4;
		}
	}
}

static void _apng_to_bgra(const BYTE *rgba,BYTE *bgra,size_t count)
{
	size_t i;
	
	for(i=0;i<count;i++)
	{
		bgra[0] = rgba[2];
		bgra[1] = rgba[1];
		bgra[2] = rgba[0];
		bgra[3] = rgba[3];
		rgba += 4;
		bgra += 4;
	}
}

static int _apng_frame_delay(const _apng_frame_t *frame)
{
	__int64 delay;
	
	if (frame->delay_den)
	{
		delay = ((__int64)frame->delay_num * 1000) / frame->delay_den;
	}
	else
	{
		delay = (__int64)frame->delay_num * 1000;
	}
	if (delay < 1)
	{
		delay = 100;
	}
	if (delay > 60000)
	{
		delay = 60000;
	}
	return (int)delay;
}

int apng_load_filename(const wchar_t *filename,void *user_data,int (*info_callback)(void *user_data,DWORD frame_count,DWORD wide,DWORD high,int has_alpha),int (*frame_callback)(void *user_data,BYTE *bgra_pixels,UINT wide,UINT high,int delay))
{
	int success;
	int frames_delivered;
	FILE *file;
	BYTE *file_data;
	__int64 file_size;
	_apng_chunk_t *chunks;
	_apng_chunk_t *chunk;
	_apng_chunk_t *ihdr;
	_apng_chunk_t *actl;
	_apng_chunk_t *trns;
	DWORD canvas_wide;
	DWORD canvas_high;
	BYTE bit_depth;
	BYTE color_type;
	BYTE compression;
	BYTE filter;
	BYTE interlace;
	int has_alpha;
	_apng_frame_t *frames;
	DWORD frame_count;
	DWORD frames_allocated;
	BYTE *canvas;
	BYTE *saved;
	size_t saved_size;
	DWORD saved_wide;
	
	success = 0;
	frames_delivered = 0;
	file_data = NULL;
	chunks = NULL;
	frames = NULL;
	frame_count = 0;
	frames_allocated = 0;
	canvas = NULL;
	saved = NULL;
	saved_size = 0;
	saved_wide = 0;
	
	if ((!filename) || (!info_callback) || (!frame_callback))
	{
		return 0;
	}
	
	file = _wfopen(filename,L"rb");
	if (!file)
	{
		return 0;
	}
	if ((_fseeki64(file,0,SEEK_END) != 0) || ((file_size = _ftelli64(file)) < 33))
	{
		fclose(file);
		return 0;
	}
	_fseeki64(file,0,SEEK_SET);
	file_data = (BYTE *)malloc((size_t)file_size);
	if ((!file_data) || (fread(file_data,1,(size_t)file_size,file) != (size_t)file_size))
	{
		free(file_data);
		fclose(file);
		return 0;
	}
	fclose(file);
	
	if (memcmp(file_data,"\211PNG\r\n\032\n",8) != 0)
	{
		goto cleanup;
	}
	
	// Parse top-level chunks. Chunk payloads point into file_data.
	{
		size_t offset;
		_apng_chunk_t **tail;
		
		offset = 8;
		tail = &chunks;
		while((offset + 12) <= (size_t)file_size)
		{
			DWORD size;
			DWORD type;
			
			size = _apng_be32(file_data + offset);
			type = _apng_be32(file_data + offset + 4);
			if (((size_t)size + 12) > ((size_t)file_size - offset))
			{
				break;
			}
			
			*tail = (_apng_chunk_t *)malloc(sizeof(_apng_chunk_t));
			if (!(*tail))
			{
				goto cleanup;
			}
			(*tail)->type = type;
			(*tail)->data = file_data + offset + 8;
			(*tail)->size = size;
			(*tail)->next = NULL;
			tail = &((*tail)->next);
			
			offset += (size_t)size + 12;
			if (type == _APNG_CHUNK('I','E','N','D'))
			{
				break;
			}
		}
	}
	
	ihdr = _apng_find_chunk(chunks,_APNG_CHUNK('I','H','D','R'));
	actl = _apng_find_chunk(chunks,_APNG_CHUNK('a','c','T','L'));
	trns = _apng_find_chunk(chunks,_APNG_CHUNK('t','R','N','S'));
	if ((!ihdr) || (ihdr->size < 13) || (!actl) || (actl->size < 8))
	{
		// GDI+ handles ordinary PNG files; this decoder only takes over APNG.
		goto cleanup;
	}
	
	canvas_wide = _apng_be32(ihdr->data);
	canvas_high = _apng_be32(ihdr->data + 4);
	bit_depth = ihdr->data[8];
	color_type = ihdr->data[9];
	compression = ihdr->data[10];
	filter = ihdr->data[11];
	interlace = ihdr->data[12];
	if (!_apng_rgba_size(canvas_wide,canvas_high))
	{
		goto cleanup;
	}
	if (_apng_be32(actl->data) > _APNG_MAX_FRAMES)
	{
		goto cleanup;
	}
	
	// Build the frame list. fcTL starts a new frame; IDAT/fdAT adds image data
	// to the current frame.
	{
		_apng_frame_t current;
		int have_current;
		
		memset(&current,0,sizeof(current));
		have_current = 0;
		
		for(chunk=chunks;chunk;chunk=chunk->next)
		{
			// fcTL is 26 bytes: sequence(4), width(4), height(4), x(4), y(4),
			// delay_num(2), delay_den(2), dispose_op(1), blend_op(1).
			if (chunk->type == _APNG_CHUNK('f','c','T','L'))
			{
				if (chunk->size >= 26)
				{
					if ((have_current) && (current.data) && (!_apng_push_frame(&frames,&frame_count,&frames_allocated,&current)))
					{
						_apng_free_frame_data(&current);
						goto cleanup;
					}
					if ((have_current) && (current.data))
					{
						memset(&current,0,sizeof(current));
					}
					
					current.wide = _apng_be32(chunk->data + 4);
					current.high = _apng_be32(chunk->data + 8);
					current.x = _apng_be32(chunk->data + 12);
					current.y = _apng_be32(chunk->data + 16);
					current.delay_num = _apng_be16(chunk->data + 20);
					current.delay_den = _apng_be16(chunk->data + 22);
					current.dispose = chunk->data[24];
					current.blend = chunk->data[25];
					if (current.dispose > 2)
					{
						current.dispose = 0;
					}
					if (current.blend > 1)
					{
						current.blend = 0;
					}
					have_current = 1;
				}
				continue;
			}
			
			if ((chunk->type == _APNG_CHUNK('I','D','A','T')) || (chunk->type == _APNG_CHUNK('f','d','A','T')))
			{
				if (!have_current)
				{
					// A frame that uses the default image's IDAT data may
					// have no preceding fcTL chunk.
					current.wide = canvas_wide;
					current.high = canvas_high;
					current.delay_num = 1;
					current.delay_den = 10;
					have_current = 1;
				}
				if (!_apng_add_frame_data(&current,chunk->data,chunk->size,chunk->type == _APNG_CHUNK('f','d','A','T')))
				{
					_apng_free_frame_data(&current);
					goto cleanup;
				}
			}
		}
		
		if ((have_current) && (current.data))
		{
			if (!_apng_push_frame(&frames,&frame_count,&frames_allocated,&current))
			{
				_apng_free_frame_data(&current);
				goto cleanup;
			}
		}
		else if (have_current)
		{
			_apng_free_frame_data(&current);
		}
	}
	
	if ((!frame_count) || (frame_count > _APNG_MAX_FRAMES))
	{
		goto cleanup;
	}
	
	// Validate every frame before calling back into VIV. A partially decoded
	// animation would otherwise leave first_frame.frame_count > 1 with only
	// one loaded frame, and VIV's animation timer would wait forever for the
	// missing frames.
	{
		DWORD i;

		for(i=0;i<frame_count;i++)
		{
			_apng_frame_t *frame;
			_apng_buffer_t frame_png;
			BYTE *pixels;
			DWORD pixels_wide;
			DWORD pixels_high;

			frame = &frames[i];
			memset(&frame_png,0,sizeof(frame_png));
			pixels = NULL;

			if ((!_apng_build_frame_png(frame->wide,frame->high,bit_depth,color_type,compression,filter,interlace,chunks,frame,&frame_png)) ||
				(!_apng_read_frame(&frame_png,&pixels,&pixels_wide,&pixels_high)) ||
				(pixels_wide != frame->wide) || (pixels_high != frame->high))
			{
				free(pixels);
				free(frame_png.data);
				goto cleanup;
			}
			free(pixels);
			free(frame_png.data);
		}
	}

	has_alpha = ((color_type == 4) || (color_type == 6) || (trns != NULL));
	{
		DWORD i;
		
		for(i=0;i<frame_count;i++)
		{
			_apng_frame_t *frame;
			
			frame = &frames[i];
			if ((!_apng_rgba_size(frame->wide,frame->high)) || (!_apng_in_rect(canvas_wide,canvas_high,frame->x,frame->y,frame->wide,frame->high)))
			{
				goto cleanup;
			}
			if ((frame->wide != canvas_wide) || (frame->high != canvas_high) || (frame->x) || (frame->y) || (frame->blend == 1))
			{
				has_alpha = 1;
			}
		}
	}
	
	if (!info_callback(user_data,frame_count,canvas_wide,canvas_high,has_alpha))
	{
		goto cleanup;
	}
	
	canvas = (BYTE *)calloc(_apng_rgba_size(canvas_wide,canvas_high),1);
	if (!canvas)
	{
		goto cleanup;
	}
	
	// Decode and composite every frame. The canvas stays RGBA while the
	// callback gets a BGRA copy because VIV packs BGR DIB rows in place.
	{
		DWORD i;
		
		for(i=0;i<frame_count;i++)
		{
			_apng_frame_t *frame;
			_apng_buffer_t frame_png;
			BYTE *pixels;
			BYTE *bgra;
			DWORD pixels_wide;
			DWORD pixels_high;
			size_t frame_size;
			
			frame = &frames[i];
			memset(&frame_png,0,sizeof(frame_png));
			pixels = NULL;
			bgra = NULL;
			
			if (i)
			{
				_apng_frame_t *previous;
				
				previous = &frames[i - 1];
				if (previous->dispose == 1)
				{
					if (_apng_in_rect(canvas_wide,canvas_high,previous->x,previous->y,previous->wide,previous->high))
					{
						_apng_clear_rect(canvas,canvas_wide,previous->x,previous->y,previous->wide,previous->high);
					}
				}
				else if ((previous->dispose == 2) && (saved) && (saved_wide == previous->wide) && (_apng_in_rect(canvas_wide,canvas_high,previous->x,previous->y,previous->wide,previous->high)))
				{
					_apng_copy_region(canvas,canvas_wide,previous->x,previous->y,
						saved,saved_wide,0,0,previous->wide,previous->high);
				}
			}
			
			if (!_apng_build_frame_png(frame->wide,frame->high,bit_depth,color_type,compression,filter,interlace,chunks,frame,&frame_png))
			{
				free(frame_png.data);
				break;
			}
			if (!_apng_read_frame(&frame_png,&pixels,&pixels_wide,&pixels_high))
			{
				free(frame_png.data);
				break;
			}
			free(frame_png.data);
			
			if ((pixels_wide != frame->wide) || (pixels_high != frame->high))
			{
				free(pixels);
				break;
			}
			
			// Save the destination region before blending for dispose-op 2.
			frame_size = _apng_rgba_size(frame->wide,frame->high);
			saved_wide = 0;
			if (frame_size > saved_size)
			{
				BYTE *new_saved;
				
				new_saved = (BYTE *)realloc(saved,frame_size);
				if (new_saved)
				{
					saved = new_saved;
					saved_size = frame_size;
				}
			}
			if ((saved) && (saved_size >= frame_size))
			{
				_apng_copy_region(saved,frame->wide,0,0,
					canvas,canvas_wide,frame->x,frame->y,frame->wide,frame->high);
				saved_wide = frame->wide;
			}
			
			_apng_blend_rect(canvas,canvas_wide,pixels,frame->x,frame->y,frame->wide,frame->high,frame->blend);
			free(pixels);
			
			bgra = (BYTE *)malloc(_apng_rgba_size(canvas_wide,canvas_high));
			if (!bgra)
			{
				break;
			}
			_apng_to_bgra(canvas,bgra,(size_t)canvas_wide * canvas_high);
			
			if (!frame_callback(user_data,bgra,canvas_wide,canvas_high,_apng_frame_delay(frame)))
			{
				free(bgra);
				break;
			}
			free(bgra);
			frames_delivered++;
		}
		
		if (frames_delivered)
		{
			success = 1;
		}
	}

cleanup:
	free(saved);
	free(canvas);
	{
		DWORD i;
		
		for(i=0;i<frame_count;i++)
		{
			_apng_free_frame_data(&frames[i]);
		}
	}
	free(frames);
	_apng_free_chunks(chunks);
	free(file_data);
	return success;
}
