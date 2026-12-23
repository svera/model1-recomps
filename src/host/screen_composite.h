#pragma once

#include "crt_colours.h"

class screen_composite
{
public:
	~screen_composite() { release(); }
	screen_composite() = default;
	screen_composite(const screen_composite &) = delete;
	screen_composite &operator=(const screen_composite &) = delete;

	void release()
	{
		if (texture) SDL_DestroyTexture(texture);
		texture = nullptr;
		renderer = nullptr;
		width = height = 0;
	}

	bool begin(SDL_Renderer *ren)
	{
		int w = 0, h = 0;
		Uint8 r, g, b, a;
		if (SDL_GetRenderTarget(ren)) return SDL_SetError("screen composition requires the window render target");
		if (!SDL_GetRenderOutputSize(ren, &w, &h)) return false;
		if (w <= 0 || h <= 0) return SDL_SetError("invalid screen composition size %dx%d", w, h);
		if (!SDL_GetRenderLogicalPresentation(ren, &logical_width, &logical_height, &presentation) ||
			!SDL_GetRenderDrawColor(ren, &r, &g, &b, &a)) return false;
		if (renderer != ren || width != w || height != h) {
			release();
			texture = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
			if (!texture) return false;
			if (!SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE) ||
				!SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST)) {
				release();
				return false;
			}
			renderer = ren;
			width = w;
			height = h;
		}
		if (!SDL_SetRenderTarget(ren, texture)) return false;
		const bool prepared = SDL_SetRenderLogicalPresentation(ren, logical_width, logical_height, presentation) &&
			SDL_SetRenderDrawColor(ren, 0, 0, 0, 255) && SDL_RenderClear(ren);
		const bool color_restored = SDL_SetRenderDrawColor(ren, r, g, b, a);
		if (!prepared || !color_restored) {
			if (!SDL_SetRenderTarget(ren, nullptr))
				SDL_Log("screen composition: could not restore render target: %s", SDL_GetError());
			return false;
		}
		return true;
	}

	bool finish(SDL_Renderer *ren, const SDL_FRect &picture, crt::Colours &colours, int preset, int bright, int gamma)
	{
		if (ren != renderer || !texture || SDL_GetRenderTarget(ren) != texture)
			return SDL_SetError("screen composition is not active on this renderer");
		if (!SDL_SetRenderTarget(ren, nullptr)) return false;
		if (!SDL_SetRenderLogicalPresentation(ren, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED)) return false;
		const bool drawn = colours.draw(ren, texture, &picture, preset, bright, gamma, &picture);
		const bool restored = SDL_SetRenderLogicalPresentation(ren, logical_width, logical_height, presentation);
		return drawn && restored;
	}

private:
	SDL_Renderer *renderer = nullptr;
	SDL_Texture *texture = nullptr;
	int width = 0, height = 0;
	int logical_width = 0, logical_height = 0;
	SDL_RendererLogicalPresentation presentation = SDL_LOGICAL_PRESENTATION_DISABLED;
};
