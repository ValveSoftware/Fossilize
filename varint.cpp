/* Copyright (c) 2018 Hans-Kristian Arntzen
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include "varint.hpp"
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace Fossilize
{
size_t compute_size_varint(const uint32_t *words, size_t word_count)
{
	size_t size = 0;
#if defined(__GNUC__) || defined(__clang__)
	static const uint8_t clz_to_len[32] = {
		5, 5, 5, 5,
		4, 4, 4, 4, 4, 4, 4,
		3, 3, 3, 3, 3, 3, 3,
		2, 2, 2, 2, 2, 2, 2,
		1, 1, 1, 1, 1, 1, 1
	};
	for (size_t i = 0; i < word_count; i++)
		size += clz_to_len[__builtin_clz(words[i] | 1u)];
#elif defined(_MSC_VER)
	static const uint8_t bsr_to_len[32] = {
		1, 1, 1, 1, 1, 1, 1,
		2, 2, 2, 2, 2, 2, 2,
		3, 3, 3, 3, 3, 3, 3,
		4, 4, 4, 4, 4, 4, 4,
		5, 5, 5, 5
	};
	for (size_t i = 0; i < word_count; i++)
	{
		unsigned long idx = 0;
		_BitScanReverse(&idx, words[i] | 1u);
		size += bsr_to_len[idx];
	}
#else
	for (size_t i = 0; i < word_count; i++)
	{
		uint32_t w = words[i];
		if (w < (1u << 7))
			size += 1;
		else if (w < (1u << 14))
			size += 2;
		else if (w < (1u << 21))
			size += 3;
		else if (w < (1u << 28))
			size += 4;
		else
			size += 5;
	}
#endif
	return size;
}

uint8_t *encode_varint(uint8_t *buffer, const uint32_t *words, size_t word_count)
{
	for (size_t i = 0; i < word_count; i++)
	{
		uint32_t w = words[i];
		if (w < (1u << 7))
		{
			buffer[0] = uint8_t(w);
			buffer += 1;
		}
		else if (w < (1u << 14))
		{
			buffer[0] = uint8_t(0x80u | (w & 0x7fu));
			buffer[1] = uint8_t(w >> 7);
			buffer += 2;
		}
		else if (w < (1u << 21))
		{
			buffer[0] = uint8_t(0x80u | (w & 0x7fu));
			buffer[1] = uint8_t(0x80u | ((w >> 7) & 0x7fu));
			buffer[2] = uint8_t(w >> 14);
			buffer += 3;
		}
		else if (w < (1u << 28))
		{
			buffer[0] = uint8_t(0x80u | (w & 0x7fu));
			buffer[1] = uint8_t(0x80u | ((w >> 7) & 0x7fu));
			buffer[2] = uint8_t(0x80u | ((w >> 14) & 0x7fu));
			buffer[3] = uint8_t(w >> 21);
			buffer += 4;
		}
		else
		{
			buffer[0] = uint8_t(0x80u | (w & 0x7fu));
			buffer[1] = uint8_t(0x80u | ((w >> 7) & 0x7fu));
			buffer[2] = uint8_t(0x80u | ((w >> 14) & 0x7fu));
			buffer[3] = uint8_t(0x80u | ((w >> 21) & 0x7fu));
			buffer[4] = uint8_t(w >> 28);
			buffer += 5;
		}
	}
	return buffer;
}

bool decode_varint(uint32_t *words, size_t words_size, const uint8_t *buffer, size_t buffer_size)
{
	const uint8_t *ptr = buffer;
	const uint8_t *end = buffer + buffer_size;

	for (size_t i = 0; i < words_size; i++)
	{
		if (ptr >= end)
			return false;

		uint32_t b0 = *ptr++;
		if ((b0 & 0x80u) == 0)
		{
			words[i] = b0;
			continue;
		}

		if (ptr >= end)
			return false;

		uint32_t b1 = *ptr++;
		if ((b1 & 0x80u) == 0)
		{
			words[i] = (b0 & 0x7fu) | (b1 << 7);
			continue;
		}

		uint32_t w = (b0 & 0x7fu) | ((b1 & 0x7fu) << 7);
		uint32_t shift = 14;
		for (;;)
		{
			if (ptr >= end || shift >= 32u)
				return false;

			uint32_t b = *ptr++;
			w |= (b & 0x7fu) << shift;
			if ((b & 0x80u) == 0)
				break;
			shift += 7;
		}
		words[i] = w;
	}

	return ptr == end;
}
}
