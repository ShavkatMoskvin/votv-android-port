// ue_wrap/desk/signal_dynamic.cpp -- Fstruct_signalDataDynamic codec (UTF-16 Android-safe).

#include "ue_wrap/desk/signal_dynamic.h"

#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/fstring_utils.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"

#include <cstring>

namespace ue_wrap::signal_dynamic {

namespace R = ue_wrap::reflection;

namespace {

std::wstring ReadFString(const uint8_t* p) {
    R::FString s{};
    std::memcpy(&s, p, sizeof(s));
    return ue_wrap::bridge::FromEngineFString(s);
}

std::wstring ReadFNameLeaf(const uint8_t* p) {
    R::FName n{};
    std::memcpy(&n, p, sizeof(n));
    if (n.ComparisonIndex == 0 && n.Number == 0) return {};
    return R::ToString(n);
}

bool WriteFNameField(uint8_t* p, const std::wstring& leaf) {
    R::FName n{};
    if (!leaf.empty()) {
        n = ue_wrap::fname_utils::StringToFName(leaf);
        if (n.ComparisonIndex == 0 && n.Number == 0) return false;
    }
    std::memcpy(p, &n, sizeof(n));
    return true;
}

constexpr int32_t kImageSanity = 4 * 1024 * 1024;

struct ByteArray {
    uint8_t* data;
    int32_t  num;
    int32_t  max;
};

}  // namespace

bool ReadStruct(const void* base, Row& out, bool withImage) {
    if (!base) return false;
    const uint8_t* p = static_cast<const uint8_t*>(base);
    out.name   = ReadFString(p + kOff_name);
    out.id     = ReadFString(p + kOff_id);
    out.object = ReadFNameLeaf(p + kOff_object);
    out.signal = ReadFNameLeaf(p + kOff_signal);
    std::memcpy(&out.level, p + kOff_level, sizeof(out.level));
    std::memcpy(&out.polarity, p + kOff_polarity, sizeof(out.polarity));
    std::memcpy(&out.size, p + kOff_size, sizeof(out.size));
    std::memcpy(&out.decoded, p + kOff_decoded, sizeof(out.decoded));
    std::memcpy(&out.date, p + kOff_date, sizeof(out.date));
    out.isCopy = *(p + kOff_isCopy) != 0;
    std::memcpy(&out.locX, p + kOff_loc + 0, sizeof(float));
    std::memcpy(&out.locY, p + kOff_loc + 4, sizeof(float));
    out.frequency  = *(p + kOff_freq);
    out.quality    = *(p + kOff_qual);
    out.objectType = *(p + kOff_objType);
    std::memcpy(&out.downloadedAtQuality, p + kOff_daq, sizeof(float));
    out.hasData = out.size > 0.0f;
    out.image.clear();
    if (withImage) {
        ByteArray img{};
        std::memcpy(&img, p + kOff_image, sizeof(img));
        if (img.data && img.num > 0 && img.num <= kImageSanity) out.image.assign(img.data, img.data + img.num);
    }
    return true;
}

bool WriteStructLive(void* base, const Row& in) {
    if (!base) return false;
    uint8_t* p = static_cast<uint8_t*>(base);
    if (!ue_wrap::fstring_utils::MintFString(in.name, p + kOff_name)) return false;
    if (!ue_wrap::fstring_utils::MintFString(in.id, p + kOff_id)) return false;
    if (!WriteFNameField(p + kOff_object, in.object)) return false;
    if (!WriteFNameField(p + kOff_signal, in.signal)) return false;
    std::memcpy(p + kOff_level, &in.level, sizeof(in.level));
    std::memcpy(p + kOff_polarity, &in.polarity, sizeof(in.polarity));
    std::memcpy(p + kOff_size, &in.size, sizeof(in.size));
    std::memcpy(p + kOff_decoded, &in.decoded, sizeof(in.decoded));
    std::memcpy(p + kOff_date, &in.date, sizeof(in.date));
    *(p + kOff_isCopy) = in.isCopy ? 1 : 0;
    std::memcpy(p + kOff_loc + 0, &in.locX, sizeof(float));
    std::memcpy(p + kOff_loc + 4, &in.locY, sizeof(float));
    *(p + kOff_freq) = in.frequency;
    *(p + kOff_qual) = in.quality;
    *(p + kOff_objType) = in.objectType;
    std::memcpy(p + kOff_daq, &in.downloadedAtQuality, sizeof(float));
    int32_t zero = 0;
    std::memcpy(p + kOff_image + 8, &zero, sizeof(zero));
    return true;
}

bool BuildParamBytes(const Row& in, uint8_t out[kStride]) {
    if (!out) return false;
    std::memset(out, 0, kStride);
    if (!in.name.empty()) ue_wrap::fstring_utils::MintFString(in.name, out + kOff_name);
    if (!in.id.empty()) ue_wrap::fstring_utils::MintFString(in.id, out + kOff_id);
    if (!WriteFNameField(out + kOff_object, in.object)) return false;
    if (!WriteFNameField(out + kOff_signal, in.signal)) return false;
    std::memcpy(out + kOff_level, &in.level, sizeof(in.level));
    std::memcpy(out + kOff_polarity, &in.polarity, sizeof(in.polarity));
    std::memcpy(out + kOff_size, &in.size, sizeof(in.size));
    std::memcpy(out + kOff_decoded, &in.decoded, sizeof(in.decoded));
    std::memcpy(out + kOff_date, &in.date, sizeof(in.date));
    out[kOff_isCopy] = in.isCopy ? 1 : 0;
    std::memcpy(out + kOff_loc + 0, &in.locX, sizeof(float));
    std::memcpy(out + kOff_loc + 4, &in.locY, sizeof(float));
    out[kOff_freq] = in.frequency;
    out[kOff_qual] = in.quality;
    out[kOff_objType] = in.objectType;
    std::memcpy(out + kOff_daq, &in.downloadedAtQuality, sizeof(float));
    if (!in.image.empty()) {
        ByteArray img{};
        img.data = const_cast<uint8_t*>(in.image.data());
        img.num = static_cast<int32_t>(in.image.size());
        img.max = img.num;
        std::memcpy(out + kOff_image, &img, sizeof(img));
    }
    return true;
}

}  // namespace ue_wrap::signal_dynamic
