// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Sortie VGA (LCD_CAM de l'ESP32-S3).
// Auteur : Luc Dion, d'après la librairie ESP32-S3 VGA de bitluni (https://github.com/bitluni/ESP32-S3-VGA).

#ifndef VGA_H
#define VGA_H

#include "vga_frame.h"

class VGA
{
	public:
	Mode mode;
	int bufferCount;
	int bits;
	PinConfig pins;
	int backBuffer;
	VgaFrame *dmaBuffer;
	bool usePsram;
	int dmaChannel;

	public:
	VGA();
	~VGA();
	bool init(const PinConfig pins, const Mode mode, int bits);
	bool Reinit(const PinConfig pins, const Mode mode, int bits);

	bool prepareAlternate(const Mode altMode);
	bool hasAlternate(const Mode m) const;
	bool switchToAlternate(void (*waitSync)(void) = 0);
	Mode altMode;
	VgaFrame *altBuffer;
	bool start();
	bool stop();
	bool show();
	void clear(int rgb = 0);
	void dot(int x, int y, uint8_t r, uint8_t g, uint8_t b);
	void dot(int x, int y, int rgb);
	uint8_t getPixel(int x, int y);
	int rgb(uint8_t r, uint8_t g, uint8_t b);
	void drawLineFromMemory8(int x, int y, const uint8_t* memStart);
	void drawLineFromMemory256(int x, int y, const uint8_t* memStart);

	protected:
	void attachPinToSignal(int pin, int signal);
	void programTimings(const Mode &mode);

};

#endif
