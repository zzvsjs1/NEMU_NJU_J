.section .rodata

.global nmidi_font
nmidi_font:
    .incbin "assets/dm-sans.4bpp"

.global nmidi_unicode
nmidi_unicode:
    .incbin "assets/noto.2bpp"
    .incbin "assets/OFL.txt"

.section .note.GNU-stack,"",@progbits
