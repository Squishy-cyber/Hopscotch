#ifndef BS_GLES1_GAME_TEXTURE_POLICY_H
#define BS_GLES1_GAME_TEXTURE_POLICY_H
#include <stdbool.h>
#include <string.h>

/* Check parsed GEN8 identity, never the ROM's directory or data.win filename.
 * Work is bounded to the title prefix and happens only at cache startup. */
static bool gles1PizzaTowerTitle(const char* title) {
    if(!title)return false;
    while(*title==' ' || *title=='\t')++title;
    const char* wanted="pizzatower";
    while(*wanted) {
        while(*title==' ' || *title=='_' || *title=='-')++title;
        unsigned char c=(unsigned char)*title;
        if(c>='A' && c<='Z')c+='a'-'A';
        if(c!=(unsigned char)*wanted++)return false;
        ++title;
    }
    /* Accept PizzaTower_GM2, Pizza Tower SAGE 2019 and version suffixes, but
     * avoid matching another name such as PizzaTowerDefense. */
    unsigned char c=(unsigned char)*title;
    return !(c>='A' && c<='Z') && !(c>='a' && c<='z');
}
static int gles1GameTextureSide(const char* option,const char* fileName,
                                const char* name,const char* displayName) {
    if(!option)return 0; // Legacy adaptive behavior for direct launches.
    if(!strcmp(option,"64"))return 64;
    if(!strcmp(option,"128"))return 128;
    if(strcmp(option,"pizza-tower"))return 0;
    return gles1PizzaTowerTitle(fileName) || gles1PizzaTowerTitle(name) ||
           gles1PizzaTowerTitle(displayName)?64:128;
}
#endif
