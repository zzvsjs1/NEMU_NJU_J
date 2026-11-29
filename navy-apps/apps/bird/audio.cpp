#include <SDL.h>

// Bird's Navy WAV loader defines its own three-field clip type under the SDL
// converter's name. Give that private type a distinct name after loading SDL.
#define SDL_AudioCVT BirdAudioClip
#include "repo/src/Audio.cpp"
