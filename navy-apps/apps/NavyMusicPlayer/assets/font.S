.section .rodata

.global navy_music_player_font
navy_music_player_font:
    .incbin "assets/dm-sans.4bpp"

.global navy_music_player_unicode
navy_music_player_unicode:
    .incbin "assets/noto.2bpp"
    .incbin "assets/OFL.txt"
    .incbin "assets/COPYING.Xiph"

.section .note.GNU-stack,"",@progbits
