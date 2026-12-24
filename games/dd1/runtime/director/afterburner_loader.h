#pragma once

#include "lval.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dd {

struct AbmpEntry {
    uint32_t resId = 0;
    char tag[5] = {};
    uint32_t offset = 0;
    uint32_t compSize = 0;
    uint32_t uncompSize = 0;
    uint32_t compType = 0;
};

struct KeyEntry {
    uint32_t sectionId = 0;
    uint32_t castId = 0;
    char tag[5] = {};
};

class AfterburnerArchive {
public:
    bool loadFromMemory(const uint8_t* data, size_t size, size_t baseOffset = 0, std::string sourceName = {});
    bool loadFromFile(const std::string& path, size_t baseOffset = 0);

    bool hasChunk(uint32_t resId) const { return abmp_.count(resId) > 0; }
    bool getChunk(uint32_t resId, std::vector<uint8_t>& out, std::string* outTag = nullptr) const;
    std::vector<uint32_t> findChunksByTag(const char* tag4) const;
    std::vector<KeyEntry> parseKeyTable() const;
    std::vector<uint32_t> parseCasTable() const;

    bool littleEndian() const { return le_; }
    const std::string& sourceName() const { return sourceName_; }

private:
    std::vector<uint8_t> data_;
    size_t baseOffset_ = 0;
    size_t fgeiOffset_ = 0;
    bool le_ = true;
    std::string sourceName_;
    std::unordered_map<uint32_t, AbmpEntry> abmp_;
    std::unordered_map<uint32_t, std::vector<uint8_t>> ils_;
};

struct TextStyleInfo {
    std::string fontName = "Daniel *";
    int fontSize = 18;
    uint8_t r = 0, g = 0, b = 0;
    int alignment = 0; // 0=left, 1=center, 2=right
    bool bold = false;
    bool italic = false;
    int boxWidth = 200;
    int boxHeight = 32;
};

struct SoundAsset {
    std::vector<int16_t> pcm; // interleaved stereo or mono 16-bit PCM
    int sampleRate = 22050;
    int channels = 1;
    bool decoded = false;
};

struct CastMember {
    int castLibNum = 0;
    int memberNum = 0;
    uint32_t castResId = 0;
    int castType = 0; // 1=bitmap, 2=filmloop, 4=palette, 6=sound, 11=script, 15=xtra(text/font)
    std::string name;
    int scriptId = 0;

    // Bitmap metadata & decoded image (lazy-decoded)
    int bmWidth = 0;
    int bmHeight = 0;
    int bmDepth = 8;
    int bmPitch = 0;
    int regX = 0;
    int regY = 0;
    uint8_t bmFlags = 0;
    int16_t clutCastLib = -1;
    int16_t clutId = -101;
    uint32_t bitdResId = 0;
    uint32_t edimResId = 0;
    uint32_t alfaResId = 0;
    std::shared_ptr<ImageBuffer> image;
    std::shared_ptr<ImageBuffer> maskedImage; // cached Ink 9 (Mask) RGBA using memberNum + 1
    bool imageDecoded = false;
    bool textDirty = false;

    // Palette (CLUT)
    std::vector<uint32_t> palette; // 256 ARGB entries

    // Text / XMED
    uint32_t xmedResId = 0;
    bool isFont = false;
    std::string text;
    std::string html;
    TextStyleInfo textStyle;

    // Sound
    SoundAsset sound;
};

struct CastLib {
    int number = 0; // 1-based Director castLib number
    int minMember = 1; // from MCsL
    std::string name;
    std::string relPath;
    std::unique_ptr<AfterburnerArchive> archive;
    std::vector<std::unique_ptr<CastMember>> members; // indexed by memberNum (1-based)
    std::unordered_map<std::string, int> nameToNum; // lowercased name -> memberNum
};

// Asset provider abstraction (filesystem on host, AAssetManager on Android)
using AssetReadFn = std::function<bool(const std::string& relPath, std::vector<uint8_t>& out)>;

class FontBank;

class AssetManager {
public:
    AssetManager();
    ~AssetManager();

    bool loadAll(AssetReadFn reader);
    CastLib* getCastLib(int num);
    CastLib* getCastLibByName(std::string_view name);
    int castLibCount() const { return static_cast<int>(castLibs_.size()) - 1; } // 1-based

    CastMember* findMember(int castLibNum, int memberNum);
    CastMember* findMemberByName(std::string_view name, int castLibNum = 0);
    CastMember* createDynamicMember(int castLibNum, int castType);

    std::shared_ptr<ImageBuffer> getMemberImage(CastMember* m);
    std::shared_ptr<ImageBuffer> getMemberImageForInk(CastMember* m, int ink);
    bool ensureSoundDecoded(CastMember* m);
    void renderTextMember(CastMember* m);

    const AfterburnerArchive* mainMovieArchive() const;

private:
    void indexCastLib(CastLib& cl);
    void decodeBitmapMember(CastLib& cl, CastMember& m);
    void parseXmedChunk(const std::vector<uint8_t>& raw, CastMember& m);
    void loadPaletteForMember(CastLib& cl, const CastMember& m, uint32_t outPal[256]);

    std::vector<std::unique_ptr<CastLib>> castLibs_; // 1-based (index 0 unused)
    std::unordered_map<std::string, int> castNameToNum_;
    std::unique_ptr<FontBank> fontBank_;
};

// Decode Windows/Mac system palettes & Director RLE bitmaps
void getStandardPalette(int clutId, uint32_t outPal[256]);

} // namespace dd
