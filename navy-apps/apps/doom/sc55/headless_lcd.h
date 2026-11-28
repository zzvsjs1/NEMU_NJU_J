#pragma once
#include <cstdint>

// The MCU only writes to the LCD. With no display attached, Nuked-SC55
// already ignores those writes. Navy's single-thread runtime has no std::mutex.
struct lcd_t
{
};

inline void LCD_Enable(lcd_t &, bool)
{
}

inline void LCD_Write(lcd_t &, uint32_t, uint8_t)
{
}
