# Other people's work in VitaminK

## dynarmic
The ARM recompiler. Fetched when building, not included here. By merryhime and contributors, 0BSD licence.
https://github.com/azahar-emu/dynarmic. It brings its own libraries: mcl and biscuit (MIT), fmt (MIT), xbyak (BSD-3-Clause), Zydis (MIT), oaknut (MIT), robin-map (MIT), Boost headers (BSL-1.0).

## zlib
By Jean-loup Gailly and Mark Adler, zlib licence.

## FreeType
Reads fonts. Fetched when building. One file of its older version 2.4.8, which draws the letters, is included unchanged in `third_party/freetype-2.4.8`, with the licence. Used under the FreeType Licence: portions of this software are copyright © 1996-2026 The FreeType Project (https://freetype.org). All rights reserved.

## LibAtrac9
Decodes ATRAC9 sound. By Alex Barney, MIT licence, included unchanged in `third_party/libatrac9` with the licence. https://github.com/Thealexbarney/LibAtrac9

## LZMA SDK
Unpacks .7z archives. By Igor Pavlov, public domain. Part of version 26.07, included unchanged in `third_party/lzma`. https://github.com/ip7z/7zip

## vgmstream
`src/generated/hevag.inc`, the numbers for HE-VAG sound, come from it. Copyright (c) 2008-2025 Adam Gashlin, Fastelbja, Ronny Elfert, bnnm, Christopher Snowhill, NicknineTheEagle, bxaimc, Thealexbarney, CyberBotX, EdnessP, et al.

    Permission to use, copy, modify, and distribute this software for any purpose with or without fee is hereby granted, provided that the above copyright notice and this permission notice appear in all copies.

    THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

## powervr_sgx
Nothing of it is included, but its notes on the SGX545's instructions (https://github.com/The1TrueJoe/powervr_sgx, MIT and GPL-2.0) filled in what the Vita Development Wiki leaves out.

## vita-headers
`src/generated/nids.inc` (function names and numbers) is made from its database.

    Copyright 2017 vitasdk
    
    Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
    
    The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
    
    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Vulkan headers
By the Khronos Group, Apache-2.0 or MIT licence. Used when building, not included here.

## How the Vita's graphics processor is programmed
The shader translator in `src/gxm` was written from the Vita Development Wiki's SGX543 page (https://wiki.henkaku.xyz/vita/SGX543, CC BY 4.0), which `src/gxm/constants.inc` also takes its tables from, and from compiled shaders whose source is public.

## Shaders used only for testing
`tests/shaders/programs/sdl_*.gxp` come from SDL (Copyright (C) 1997-2026 Sam Lantinga and contributors, zlib licence). `vita2d_*.gxp` come from libvita2d (https://github.com/xerpi/libvita2d), Copyright (c) 2015 Sergi Granell, MIT licence. The others there come from VitaGXM (https://github.com/hypnomalice/VitaGXM), by hypnomalice, MIT licence. None of them are part of the app, except that the graphics test that comes with it uses SDL's and VitaGXM's `skinned_lit_v`.

## Screen font
`tests/selftest/font8x8.h` comes from the PSPSDK.

    Copyright (c) 2005  adresd
    Copyright (c) 2005  Marcus R. Brown
    Copyright (c) 2005  James Forshaw
    Copyright (c) 2005  John Kelley
    Copyright (c) 2005  Jesper Svennevid
    All rights reserved.
    
    Redistribution and use in source and binary forms, with or without
    modification, are permitted provided that the following conditions
    are met:
    1. Redistributions of source code must retain the above copyright
       notice, this list of conditions and the following disclaimer.
    2. Redistributions in binary form must reproduce the above copyright
       notice, this list of conditions and the following disclaimer in the
       documentation and/or other materials provided with the distribution.
    3. The names of the authors may not be used to endorse or promote products
       derived from this software without specific prior written permission.
    
    THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
    IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
    OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
    IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY DIRECT, INDIRECT,
    INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
    NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
    DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
    THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
    (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
    THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## psp2rela
How the compact relocations in Sony's modules are laid out was learned from its source (https://github.com/Princess-of-Sleeping/psp2rela, MIT licence, © 2021 Princess-of-Sleeping). None of its code is here.
