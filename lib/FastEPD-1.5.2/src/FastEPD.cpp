// Modified by Terminator Reader for local board and display support.

//
// FastEPD
// Copyright (c) 2024 BitBank Software, Inc.
// Written by Larry Bank (bitbank@pobox.com)
//
// This file contains the C++ wrapper functions
// which call the C code doing the actual work.
// This allows for both C++ and C code to make
// use of all of the library features
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//    http://www.apache.org/licenses/LICENSE-2.0
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//===========================================================================
//
#ifdef ARDUINO
#include <Wire.h>
#endif
#include "FastEPD.h"
#include "arduino_io.inl"
#include "FastEPD.inl"
#include "bb_ep_gfx.inl"

//#pragma GCC optimize("O2")
// Display how much time each operation takes on the serial monitor
#define SHOW_TIME

int FASTEPD::getStringBox(const char *text, BB_RECT *pRect)
{
    return bbepGetStringBox(&_state, text, pRect);
}
#ifdef ARDUINO
void FASTEPD::getStringBox(const String &str, BB_RECT *pRect)
{
    bbepGetStringBox(&_state, str.c_str(), pRect);
}
#endif
void FASTEPD::setCursor(int x, int y)
{
    if (x >= 0) {
        _state.iCursorX = x;
    }
    if (y >= 0) {
        _state.iCursorY = y;
    }
}
//
// Copy the current pixels to the previous for partial updates after powerup
//
void FASTEPD::backupPlane(void)
{
    bbepBackupPlane(&_state);
}

void FASTEPD::begin1bppOverlay(uint8_t currentColor, uint8_t previousColor)
{
    bbepSetMode(&_state, BB_MODE_1BPP);
    bbepBegin1bppOverlay(&_state, currentColor, previousColor);
}

bool FASTEPD::enableVisibleTracking(int footerHeight)
{
    if (footerHeight < 0 || _state.native_width < 8 || _state.native_height <= 0 ||
        (_state.native_width & 7)) return false;
    int left = 0, top = 0, right = _state.native_width, height = _state.native_height;
    if (footerHeight > 0) {
        if (_state.rotation == 90) {
            left = right - min(footerHeight, right);
        } else if (_state.rotation == 270) {
            right = min(footerHeight, right);
        } else {
            const int rows = min(footerHeight, height);
            if (_state.rotation == 0) top = height - rows;
            height = rows;
        }
    }
    const int leftByte = left / 8;
    const int pitch = (right + 7) / 8 - leftByte;
    if (_state.pVisibleBW && _state.visibleLeftByte == leftByte && _state.visibleTop == top &&
        _state.visiblePitch == pitch && _state.visibleHeight == height) {
        _state.visibleFooterHeight = footerHeight;
        return true;
    }
    const size_t size = (size_t)pitch * height;
    uint8_t *visible = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!visible) return false;
    memset(visible, 0xff, size);
    int knownLeft = max(leftByte, _state.visibleKnownLeftByte);
    int knownRight = min(leftByte + pitch, _state.visibleKnownRightByte);
    int knownTop = max(top, _state.visibleKnownTop);
    int knownBottom = min(top + height, _state.visibleKnownBottom);
    if (_state.pVisibleBW && knownLeft < knownRight && knownTop < knownBottom) {
        for (int y = knownTop; y < knownBottom; ++y) {
            const uint8_t *src = _state.pVisibleBW + (y - _state.visibleTop) * _state.visiblePitch;
            uint8_t *dst = visible + (y - top) * pitch;
            memcpy(dst + (knownLeft - leftByte), src + (knownLeft - _state.visibleLeftByte),
                   knownRight - knownLeft);
        }
    } else {
        knownLeft = knownRight = knownTop = knownBottom = 0;
    }
    free(_state.pVisibleBW);
    _state.pVisibleBW = visible;
    _state.visibleLeftByte = leftByte;
    _state.visibleTop = top;
    _state.visiblePitch = pitch;
    _state.visibleHeight = height;
    _state.visibleFooterHeight = footerHeight;
    _state.visibleKnownLeftByte = knownLeft;
    _state.visibleKnownTop = knownTop;
    _state.visibleKnownRightByte = knownRight;
    _state.visibleKnownBottom = knownBottom;
    return true;
}

bool FASTEPD::copyVisibleRegion(uint8_t *pixels, int x, int y, int width, int height) const
{
    if (!pixels || !_state.pVisibleBW || width <= 0 || height <= 0 ||
        x < _state.visibleKnownLeftByte * 8 || y < _state.visibleKnownTop ||
        x > _state.visibleKnownRightByte * 8 || width > _state.visibleKnownRightByte * 8 - x ||
        y > _state.visibleKnownBottom || height > _state.visibleKnownBottom - y) return false;
    const int pitch = (width + 7) / 8;
    for (int row = 0; row < height; ++row) {
        const uint8_t *src = _state.pVisibleBW +
            (y + row - _state.visibleTop) * _state.visiblePitch;
        uint8_t *dst = pixels + row * pitch;
        memset(dst, 0xff, pitch);
        for (int col = 0; col < width; ++col) {
            const int nx = x + col;
            if (!(src[nx / 8 - _state.visibleLeftByte] & (0x80 >> (nx & 7))))
                dst[col / 8] &= (uint8_t)~(0x80 >> (col & 7));
        }
    }
    return true;
}

void FASTEPD::apply1bppContrastMask(void)
{
    if (_state.mode != BB_MODE_1BPP || !_state.pCurrent ||
        !_state.pPrevious) return;
    const int pitch = _state.native_width / 8;
    const int height = _state.native_height;
    if (_state.pVisibleBW && _state.visibleKnownLeftByte == 0 && _state.visibleKnownTop == 0 &&
        _state.visibleKnownRightByte == pitch && _state.visibleKnownBottom == height) {
        const size_t size = (size_t)pitch * height;
        for (size_t i = 0; i < size; ++i) {
            const uint8_t ink = (uint8_t)~_state.pCurrent[i];
            const uint8_t base = _state.pVisibleBW[i];
            _state.pPrevious[i] = (uint8_t)~(ink & (uint8_t)~base);
            _state.pCurrent[i] = (uint8_t)~(ink & base);
        }
        return;
    }
    // The centre has no saved background with footer tracking. Pulse black
    // for the artwork and white for a two-pixel border, leaving other pixels idle.
    for (int y = 0; y < height; ++y) {
        for (int bx = 0; bx < pitch; ++bx) {
            unsigned ink = 0;
            for (int yy = max(0, y - 2); yy <= min(height - 1, y + 2); ++yy) {
                const uint8_t *row = _state.pCurrent + yy * pitch;
                if (bx > 0) ink |= (unsigned)(uint8_t)~row[bx - 1] << 16;
                ink |= (unsigned)(uint8_t)~row[bx] << 8;
                if (bx + 1 < pitch) ink |= (uint8_t)~row[bx + 1];
            }
            const uint8_t expanded = (uint8_t)((ink | (ink << 1) | (ink << 2) |
                (ink >> 1) | (ink >> 2)) >> 8);
            const size_t i = (size_t)y * pitch + bx;
            _state.pPrevious[i] = (uint8_t)~(expanded & _state.pCurrent[i]);
        }
    }
}

void FASTEPD::seed1bppOverlayBlackRect(int x, int y, int w, int h)
{
    if (_state.mode != BB_MODE_1BPP || !_state.pCurrent ||
        !_state.pPrevious || w <= 0 || h <= 0) return;

    // Use the normal rotation-aware rasterizer for both planes. pPrevious is
    // embedded in the second half of the allocation, but temporarily making
    // it the draw target is safe and avoids a full 1bpp-plane copy.
    bbepRectangle(&_state, x, y, x + w - 1, y + h - 1, BBEP_BLACK, 1);
    uint8_t* current = _state.pCurrent;
    _state.pCurrent = _state.pPrevious;
    bbepRectangle(&_state, x, y, x + w - 1, y + h - 1, BBEP_BLACK, 1);
    _state.pCurrent = current;
}

void FASTEPD::seed1bppPreviousBlackRect(int x, int y, int w, int h)
{
    if (_state.mode != BB_MODE_1BPP || !_state.pCurrent ||
        !_state.pPrevious || w <= 0 || h <= 0) return;

    // Draw through the normal rotation-aware path, but target only the saved
    // comparison plane. The current plane remains white, so partialUpdate()
    // generates an actual black-to-white transition for this rectangle.
    uint8_t* current = _state.pCurrent;
    _state.pCurrent = _state.pPrevious;
    bbepRectangle(&_state, x, y, x + w - 1, y + h - 1, BBEP_BLACK, 1);
    _state.pCurrent = current;
}

void FASTEPD::seed1bppPreviousBlackFrameMask(int x, int y, int w, int h,
                                             int frameWidth)
{
    seed1bppPreviousFrameMask(x, y, w, h, frameWidth, BBEP_BLACK);
}

void FASTEPD::seed1bppPreviousWhiteFrameMask(int x, int y, int w, int h,
                                             int frameWidth)
{
    seed1bppPreviousFrameMask(x, y, w, h, frameWidth, BBEP_WHITE);
}

void FASTEPD::seed1bppPreviousFrameMask(int x, int y, int w, int h,
                                      int frameWidth, uint8_t previousColor)
{
    if (_state.mode != BB_MODE_1BPP || !_state.pCurrent ||
        !_state.pPrevious || w <= 0 || h <= 0 || frameWidth <= 0) return;

    uint8_t* current = _state.pCurrent;
    _state.pCurrent = _state.pPrevious;

    // One-pixel perimeter outside the old frame.
    bbepRectangle(&_state, x - 1, y - 1, x + w, y + h,
                  previousColor, 0);

    // One-pixel perimeter in the empty area immediately inside its stroke.
    const int ix1 = x + frameWidth;
    const int iy1 = y + frameWidth;
    const int ix2 = x + w - frameWidth - 1;
    const int iy2 = y + h - frameWidth - 1;
    if (ix2 >= ix1 && iy2 >= iy1) {
        bbepRectangle(&_state, ix1, iy1, ix2, iy2, previousColor, 0);
    }

    _state.pCurrent = current;
}

int FASTEPD::setCustomMatrix(const uint8_t *pMatrix, size_t matrix_size)
{
    return bbepSetCustomMatrix(&_state, pMatrix, matrix_size);
} /* setCustomMatrix() */

int FASTEPD::loadBMP(const uint8_t *pBMP, int x, int y, int iFG, int iBG)
{
    return bbepLoadBMP(&_state, pBMP, x, y, iFG, iBG);
} /* loadBMP() */

int FASTEPD::loadG5Image(const uint8_t *pG5, int x, int y, int iFG, int iBG, float fScale)
{
    return bbepLoadG5(&_state, pG5, x, y, iFG, iBG, fScale);
}

void FASTEPD::setPasses(uint8_t iPartialPasses, uint8_t iFullPasses)
{
    if (iPartialPasses > 0 && iPartialPasses < 15) { // reasonable numbers
        _state.iPartialPasses = iPartialPasses;
    }
    if (iFullPasses > 0 && iFullPasses < 15) { // reasonable numbers
        _state.iFullPasses = iFullPasses;
    }
} /* setPasses() */

void FASTEPD::setUpdateCallback(BB_UPDATE_CALLBACK *pfn, void *pUser)
{
    _state.pfnUpdateCallback = pfn;
    _state.pUpdateCallbackUser = pUser;
    _state.updateCallbackDivider = 0;
}

int FASTEPD::setRotation(int iAngle)
{
    const int rc = bbepSetRotation(&_state, iAngle);
    if (rc == BBEP_SUCCESS && _state.visibleFooterHeight > 0)
        enableVisibleTracking(_state.visibleFooterHeight);
    return rc;
}
void FASTEPD::drawPixel(int x, int y, uint8_t color)
{
    (*_state.pfnSetPixel)(&_state, x, y, color);
}
void FASTEPD::drawPixelFast(int x, int y, uint8_t color)
{
    (*_state.pfnSetPixelFast)(&_state, x, y, color);
}

void FASTEPD::drawCircle(int32_t x, int32_t y, int32_t r, uint32_t color)
{
    bbepEllipse(&_state, x, y, r, r, 0xf, color, 0);
}
void FASTEPD::fillCircle(int32_t x, int32_t y, int32_t r, uint32_t color)
{
    bbepEllipse(&_state, x, y, r, r, 0xf, color, 1);
}
void FASTEPD::drawRoundRect(int x, int y, int w, int h,
                   int r, uint8_t color)
{
    bbepRoundRect(&_state, x, y, w, h, r, color, 0);
}
void FASTEPD::fillRoundRect(int x, int y, int w, int h,
                   int r, uint8_t color)
{
    bbepRoundRect(&_state, x, y, w, h, r, color, 1);
}

void FASTEPD::freeSprite(void)
{
    if (_state.pCurrent) {
        free(_state.pCurrent);
    }
    free(_state.pVisibleBW);
    memset(&_state, 0, sizeof(_state));
} /* freeSprite() */

int FASTEPD::initSprite(int iWidth, int iHeight)
{
int rc;
    rc = bbepInitPanel(&_state, BB_PANEL_VIRTUAL, 0);
    if (rc == BBEP_SUCCESS) {
        rc = bbepSetPanelSize(&_state, iWidth, iHeight, 0, 0);
    }
    return rc;
} /* initSprite() */

int FASTEPD::drawSprite(FASTEPD *pSprite, int x, int y, int iTransparent)
{
    return bbepDrawSprite(&pSprite->_state, &_state, x, y, iTransparent);
} /* drawSprite() */

void FASTEPD::drawRect(int x, int y, int w, int h, uint8_t color)
{
    bbepRectangle(&_state, x, y, x+w-1, y+h-1, color, 0);
}

void FASTEPD::invertRect(int x, int y, int w, int h)
{
    bbepInvertRect(&_state, x, y, w, h);
}

void FASTEPD::fillRect(int x, int y, int w, int h, uint8_t color)
{
    bbepRectangle(&_state, x, y, x+w-1, y+h-1, color, 1);
}

void FASTEPD::drawLine(int x1, int y1, int x2, int y2, int iColor)
{
    bbepDrawLine(&_state, x1, y1, x2, y2, iColor);
} /* drawLine() */ 

int FASTEPD::setMode(int iMode)
{
    return bbepSetMode(&_state, iMode);
  /* setMode() */
}
void FASTEPD::ioPinMode(uint8_t u8Pin, uint8_t iMode)
{
    if (_state.pfnExtIO) {
        (*_state.pfnExtIO)(BB_EXTIO_SET_MODE, u8Pin, iMode);
    }
}
void FASTEPD::ioWrite(uint8_t u8Pin, uint8_t iValue)
{
    if (_state.pfnExtIO) {
        (*_state.pfnExtIO)(BB_EXTIO_WRITE, u8Pin, iValue);
    }
}
uint8_t FASTEPD::ioRead(uint8_t u8Pin)
{
    uint8_t val = 0;
    if (_state.pfnExtIO) {
        val = (*_state.pfnExtIO)(BB_EXTIO_READ, u8Pin, 0);
    }
    return val;
}

void FASTEPD::setBitBang(bool bBitBang)
{
    _state.bit_bang = (uint8_t)bBitBang;
} /* setBitBang() */

void FASTEPD::setItalic(bool bItalic)
{
   _state.italic = (uint8_t)bItalic;
} /* setItalic() */

void FASTEPD::setFont(int iFont)
{
    _state.iFont = iFont;
    _state.pFont = NULL;
    _state.anti_alias = 0;
} /* setFont() */

void FASTEPD::setFont(const void *pFont, bool bAntiAlias)
{
    _state.iFont = -1;
    _state.pFont = (void *)pFont;
    if (_state.mode != BB_MODE_4BPP) bAntiAlias = false; // only works in grayscale mode
    _state.anti_alias = (uint8_t)bAntiAlias;
} /* setFont() */

void FASTEPD::setTextWrap(bool bWrap)
{
    bbepSetTextWrap(&_state, (int)bWrap); 
} /* setTextWrap() */

void FASTEPD::setTextColor(int iFG, int iBG)
{
    _state.iFG = iFG;
    _state.iBG = (iBG == -1) ? iFG : iBG;
} /* setTextColor() */

void FASTEPD::drawString(const char *pText, int x, int y)
{
    if (_state.pFont) {
        bbepWriteStringCustom(&_state, (BB_FONT *)_state.pFont, x, y, (char *)pText, _state.iFG);
    } else if (_state.iFont >= FONT_6x8 && _state.iFont < FONT_COUNT) {
        bbepWriteString(&_state, x, y, (char *)pText, _state.iFont, _state.iFG);
    }
} /* drawString() */

size_t FASTEPD::write(uint8_t c) {
char szTemp[2]; // used to draw 1 character at a time to the C methods
int w=8, h=8;
static int iUnicodeCount = 0;
static uint8_t u8Unicode0, u8Unicode1;

   if (iUnicodeCount == 0) {
       if (c >= 0x80) { // start of a multi-byte character
           iUnicodeCount++;
           u8Unicode0 = c;
           return 1;
       }
   } else { // middle/end of a multi-byte character
       uint16_t u16Code;
       if (u8Unicode0 < 0xe0) { // 2 byte char, 0-0x7ff
           u16Code = (u8Unicode0 & 0x3f) << 6;
           u16Code += (c & 0x3f);
           c = bbepUnicodeTo1252(u16Code);
           iUnicodeCount = 0;
       } else { // 3 byte character 0x800 and above
           if (iUnicodeCount == 1) {
               iUnicodeCount++; // save for next byte to arrive
               u8Unicode1 = c;
               return 1;
           }
           u16Code = (u8Unicode0 & 0x3f) << 12;
           u16Code += (u8Unicode1 & 0x3f) << 6;
           u16Code += (c & 0x3f);
           c = bbepUnicodeTo1252(u16Code);
           iUnicodeCount = 0;
       }
   }
   szTemp[0] = c; szTemp[1] = 0;
   if (_state.pFont == NULL) { // use built-in fonts
      if (_state.iFont == FONT_8x8 || _state.iFont == FONT_6x8) {
        h = 8;
        w = (_state.iFont == FONT_8x8) ? 8 : 6;
      } else if (_state.iFont == FONT_12x16 || _state.iFont == FONT_16x16) {
        h = 16;
        w = (_state.iFont == FONT_12x16) ? 12:16;
      }

    if (c == '\n') {              // Newline?
      _state.iCursorX = 0;          // Reset x to zero,
      _state.iCursorY += h; // advance y one line
    } else if (c != '\r') {       // Ignore carriage returns
        if (_state.wrap && ((_state.iCursorX + w) > _state.width)) { // Off right?
            _state.iCursorX = 0;               // Reset x to zero,
            _state.iCursorY += h; // advance y one line
        }
        bbepWriteString(&_state, -1, -1, szTemp, _state.iFont, _state.iFG);
    }
  } else { // Custom font
      BB_FONT *pBBF;
      BB_FONT_SMALL *pBBFS;
      BB_GLYPH *pGlyph;
      BB_GLYPH_SMALL *pGlyphSmall;
      int first, last;

      if (*(uint16_t *)_state.pFont == BB_FONT_MARKER) {
        pBBF = (BB_FONT *)_state.pFont; pBBFS = NULL;
        first = pBBF->first;
        last = pBBF->last;
        pGlyph = &pBBF->glyphs[c - first]; pGlyphSmall = NULL;
      } else {
        pBBFS = (BB_FONT_SMALL *)_state.pFont; pBBF = NULL;
        first = pBBFS->first;
        last = pBBFS->last;
        pGlyphSmall = &pBBFS->glyphs[c - first]; pGlyph = NULL;
      }
    if (c == '\n') {
      _state.iCursorX = 0;
      _state.iCursorY += (pBBF) ? pBBF->height : pBBFS->height;
    } else if (c != '\r') {
      if (c >= first && c <= last) {
        if (pBBF) {
            w = pGlyph->width;
            h = pGlyph->height;
        } else {
            w = pGlyphSmall->width;
            h = pGlyphSmall->height;
        }
        if (w > 0 && h > 0) { // Is there an associated bitmap?
          w += (pBBF) ? pGlyph->xOffset : pGlyphSmall->xOffset;
          if (_state.wrap && (_state.iCursorX + w) > _state.width) {
            _state.iCursorX = 0;
            _state.iCursorY += h;
          }
          bbepWriteStringCustom(&_state, _state.pFont, -1, -1, szTemp, _state.iFG);
        }
      }
    }
  }
  return 1;
} /* write() */

void FASTEPD::setBrightness(uint8_t led1, uint8_t led2)
{
    bbepSetBrightness(&_state, led1, led2);
}
void FASTEPD::initLights(uint8_t led1, uint8_t led2)
{
    bbepInitLights(&_state, led1, led2);
} /* initLights() */

int FASTEPD::initCustomPanel(BBPANELDEF *pPanel, BBPANELPROCS *pProcs)
{
    _state.iPanelType = BB_PANEL_CUSTOM;
    memcpy(&_state.panelDef, pPanel, sizeof(BBPANELDEF));
    _state.pfnEinkPower = pProcs->pfnEinkPower;
    _state.pfnIOInit = pProcs->pfnIOInit;
    _state.pfnRowControl = pProcs->pfnRowControl;
    return (*(_state.pfnIOInit))(&_state);
} /* initCustomPanel() */

int FASTEPD::setPanelSize(int iPanel)
{
    return bbepSetDefinedPanel(&_state, iPanel);
}

int FASTEPD::setPanelSize(int width, int height, int flags, int iVCOM) {
    return bbepSetPanelSize(&_state, width, height, flags, iVCOM);
} /* setPanelSize() */

int FASTEPD::initPanel(int iPanel, uint32_t u32Speed)
{
    return bbepInitPanel(&_state, iPanel, u32Speed);
} /* initIO() */

int FASTEPD::einkPower(int bOn)
{
    return bbepEinkPower(&_state, bOn);
} /* einkPower() */

bool FASTEPD::servicePower(void)
{
    return bbepEinkPowerService(&_state);
} /* servicePower() */

bool FASTEPD::powerDownFailed(void) const
{
    return _state.powerDownFault != 0;
}

bool FASTEPD::powerOffVerified(void) const
{
    return _state.pfnEinkPower && !_state.pwr_on && !powerTransitionPending() &&
           !powerDownFailed() &&
           (_state.pfnEinkPower != EPDiyV7EinkPower || bbepEPDiyV7OutputsOff());
}

int FASTEPD::clearWhite(bool bKeepOn)
{
    if (!_state.pCurrent || !_state.dma_buf) return BBEP_ERROR_NO_MEMORY;
    if (bbepEinkPower(&_state, 1) != BBEP_SUCCESS) return BBEP_IO_ERROR;
    int rc = bbepClear(&_state, BB_CLEAR_DARKEN, 7, NULL);
    if (rc == BBEP_SUCCESS) rc = bbepClear(&_state, BB_CLEAR_LIGHTEN, 7, NULL);
    if (rc == BBEP_SUCCESS) rc = bbepClear(&_state, BB_CLEAR_NEUTRAL, 1, NULL);
    if (rc != BBEP_SUCCESS) return bbepUpdateError(&_state, rc);
    fillScreen((_state.mode == BB_MODE_1BPP) ? BBEP_WHITE : 0xf);
    backupPlane(); // previous buffer set to the same color
    bbepClearVisible(&_state, 0xff);
    if (!bKeepOn && !_keepPowerAfterRefresh) bbepEinkPower(&_state, 0);
    return finishRefresh(BBEP_SUCCESS);
} /* clearWhite() */

int FASTEPD::clearBlack(bool bKeepOn)
{
    if (!_state.pCurrent || !_state.dma_buf) return BBEP_ERROR_NO_MEMORY;
    if (bbepEinkPower(&_state, 1) != BBEP_SUCCESS) return BBEP_IO_ERROR;
    int rc = bbepClear(&_state, BB_CLEAR_LIGHTEN, 7, NULL);
    if (rc == BBEP_SUCCESS) rc = bbepClear(&_state, BB_CLEAR_DARKEN, 7, NULL);
    if (rc == BBEP_SUCCESS) rc = bbepClear(&_state, BB_CLEAR_NEUTRAL, 1, NULL);
    if (rc != BBEP_SUCCESS) return bbepUpdateError(&_state, rc);
    fillScreen(BBEP_BLACK);
    backupPlane(); // previous buffer set to the same color
    bbepClearVisible(&_state, 0);
    if (!bKeepOn && !_keepPowerAfterRefresh) bbepEinkPower(&_state, 0);
    return finishRefresh(BBEP_SUCCESS);
} /* clearBlack() */

int FASTEPD::prepareFastUpdate(void)
{
    if (!_state.pCurrent || !_state.dma_buf) return BBEP_ERROR_NO_MEMORY;
    if (bbepEinkPower(&_state, 1) != BBEP_SUCCESS) return BBEP_IO_ERROR;
    int rc = bbepClear(&_state, BB_CLEAR_DARKEN, 3, NULL);
    // End active driving before the potentially long CPU/SD rendering stage.
    if (rc == BBEP_SUCCESS) rc = bbepClear(&_state, BB_CLEAR_NEUTRAL, 1, NULL);
    if (rc != BBEP_SUCCESS) return bbepUpdateError(&_state, rc);
    bbepClearVisible(&_state, 0);
    return finishRefresh(BBEP_SUCCESS);
}

void FASTEPD::fillScreen(uint8_t u8Color)
{
    bbepFillScreen(&_state, u8Color);
} /* fillScreen() */

int FASTEPD::fullUpdate(int iClearMode, bool bKeepOn, BB_RECT *pRect)
{
    const int rc = bbepFullUpdate(&_state, iClearMode, bKeepOn || _keepPowerAfterRefresh, pRect);
    if (rc == BBEP_SUCCESS) ++_state.fullUpdateSerial;
    return finishRefresh(rc);
} /* fullUpdate() */

int FASTEPD::partialUpdate(bool bKeepOn, int iStartLine, int iEndLine)
{
    return finishRefresh(bbepPartialUpdate(&_state, bKeepOn || _keepPowerAfterRefresh,
                                           iStartLine, iEndLine));
} /* partialUpdate() */
int FASTEPD::partialUpdateRegion(const uint8_t *pixels, int x, int y, int width,
                                int height, bool bKeepOn, const uint8_t *mask)
{
    return finishRefresh(bbepPartialUpdateRegion(&_state, pixels, x, y, width, height,
                                                 bKeepOn || _keepPowerAfterRefresh, mask));
}
int FASTEPD::smoothUpdate(bool bKeepOn, uint8_t u8Color)
{
    return finishRefresh(bbepSmoothUpdate(&_state, bKeepOn || _keepPowerAfterRefresh, u8Color));
} /* smoothUpdate() */
