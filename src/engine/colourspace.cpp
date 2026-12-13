#include "engine/colourspace.h"

extern "C" {
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace ColourSpace {

bool isHdSize(int width, int height) {
    return width >= 1280 || height >= 720;
}

YuvInterpretation interpret(AVColorSpace colorspace, AVColorRange range, AVColorTransferCharacteristic transfer,
                            AVPixelFormat format, int width, int height) {
    YuvInterpretation result;
    const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(format);
    result.isRgbSource = descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_RGB);
    result.unsupportedTransfer = transfer == AVCOL_TRC_SMPTE2084 || transfer == AVCOL_TRC_ARIB_STD_B67;

    result.matrixFromStream = true;
    switch (colorspace) {
    case AVCOL_SPC_BT709:
        result.swsColorspace = SWS_CS_ITU709;
        result.matrixName = "BT.709";
        break;
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M:
        result.swsColorspace = SWS_CS_ITU601;
        result.matrixName = "BT.601";
        break;
    case AVCOL_SPC_SMPTE240M:
        result.swsColorspace = SWS_CS_SMPTE240M;
        result.matrixName = "SMPTE 240M";
        break;
    case AVCOL_SPC_FCC:
        result.swsColorspace = SWS_CS_FCC;
        result.matrixName = "FCC";
        break;
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL:
        result.swsColorspace = SWS_CS_BT2020;
        result.matrixName = "BT.2020";
        break;
    default:
        // Unspecified, reserved or a matrix libswscale cannot apply: use the
        // conventional choice for the frame size.
        result.matrixFromStream = false;
        if (isHdSize(width, height)) {
            result.swsColorspace = SWS_CS_ITU709;
            result.matrixName = "BT.709";
        } else {
            result.swsColorspace = SWS_CS_ITU601;
            result.matrixName = "BT.601";
        }
        break;
    }

    if (range == AVCOL_RANGE_JPEG) {
        result.fullRange = true;
        result.rangeFromStream = true;
    } else if (range == AVCOL_RANGE_MPEG) {
        result.fullRange = false;
        result.rangeFromStream = true;
    } else {
        // Deprecated "J" formats are full range by definition.
        result.fullRange = format == AV_PIX_FMT_YUVJ420P || format == AV_PIX_FMT_YUVJ422P ||
            format == AV_PIX_FMT_YUVJ444P || format == AV_PIX_FMT_YUVJ440P || format == AV_PIX_FMT_YUVJ411P;
        result.rangeFromStream = result.fullRange;
    }
    return result;
}

} // namespace ColourSpace

std::string YuvInterpretation::describe() const {
    if (isRgbSource) return "RGB source (no YUV matrix)";
    std::string text = matrixName + (matrixFromStream ? " (tagged)" : " (assumed from frame size)");
    text += fullRange ? ", full range" : ", limited range";
    text += rangeFromStream ? " (tagged)" : " (assumed)";
    if (unsupportedTransfer) text += "; HDR transfer shown without tone mapping";
    return text;
}
