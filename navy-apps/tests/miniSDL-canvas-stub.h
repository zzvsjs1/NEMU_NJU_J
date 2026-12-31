#pragma once

#include <NDL.h>

/* These standalone video tests have no display and do not open a canvas. */
int NDL_GetDisplaySize(int *w, int *h)
{
    (void)w;
    (void)h;
    return -1;
}

void NDL_OpenCanvas(int *w, int *h)
{
    (void)w;
    (void)h;
}
