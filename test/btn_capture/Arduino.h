#pragma once
#include <stdint.h>
#define INPUT 0
#define OUTPUT 1
uint32_t millis();
void delay(unsigned long ms);
int analogRead(uint8_t pin);
