#pragma once
#include <stdio.h>
#include "boot_cover_format.h"
class FASTEPD;
bool cover_image_valid(const char* asset);
bool cover_image_draw(FASTEPD& display,const CoverElement& element);
const char* cover_image_upload_path();
FILE* cover_image_open(const char* asset,const char*& media_type);
bool cover_image_install_upload(char asset[65]);
