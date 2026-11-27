/*
Copyright (C) 2009-2010 DeSmuME team

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
*/

#include "emufile.h"

#ifdef __NO_FILE_SYSTEM__

#include "rom-catalogue.h"
#include "roms.h"

void EMUFILE_FILE::open(const char *fname, const char *mode)
{
    this->curpos = 0;
    strcpy(this->mode, mode);
    if (rom_count == 0)
    {
        printf("No built-in ROMs available\n");
        this->data = nullptr;
        this->filesize = 0;
        this->fname = fname;
        this->failbit = true;
        return;
    }

    int index = 0;
    while (index < rom_count && strcmp(rom_names[index], fname) != 0)
        index++;

    if (index == rom_count)
    {
        index = 0;
        printf("ROM '%s' not found, using default ROM '%s'\n", fname, rom_names[index]);
    }
    else
        printf("Found ROM '%s'\n", fname);

    this->data = rom_images[index].data;
    this->filesize = rom_images[index].size;
    this->fname = rom_names[index];
    this->failbit = false;
}

#else

void EMUFILE_FILE::open(const char *fname, const char *mode)
{
    fp = fopen(fname, mode);

    if (!fp)
    {
        failbit = true;
    }
    this->fname = fname;
    strcpy(this->mode, mode);
}

#endif
