/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIClipboardHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionUtilities.h"

namespace WebKit {

// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/clipboard/setImageData
// The image is decoded first (a broken one rejects, as in Firefox), and
// written as PNG, the type every Haiku application reads.
static constexpr auto setImageDataSource = "(function (data, type) {\n"
    "  return (async () => {\n"
    "    if (!(data instanceof ArrayBuffer))\n"
    "      throw new TypeError('Type error for parameter imageData (Expected an ArrayBuffer) for clipboard.setImageData.');\n"
    "    if (type !== 'png' && type !== 'jpeg')\n"
    "      throw new TypeError('Type error for parameter imageType (Invalid enumeration value \"' + type + '\") for clipboard.setImageData.');\n"
    "    let bitmap;\n"
    "    try {\n"
    "      bitmap = await createImageBitmap(new Blob([data], { type: 'image/' + type }));\n"
    "    } catch (e) {\n"
    "      throw new Error('Data is not a valid ' + type + ' image');\n"
    "    }\n"
    "    const canvas = new OffscreenCanvas(bitmap.width, bitmap.height);\n"
    "    canvas.getContext('2d').drawImage(bitmap, 0, 0);\n"
    "    bitmap.close();\n"
    "    const png = await canvas.convertToBlob({ type: 'image/png' });\n"
    "    await navigator.clipboard.write([new ClipboardItem({ 'image/png': png })]);\n"
    "  })();\n"
    "})"_s;

JSValueRef WebExtensionAPIClipboardHaiku::setImageData(JSContextRef context, JSValueRef imageData, const String& imageType)
{
    JSValueRef exception = nullptr;
    JSValueRef function = JSEvaluateScript(context, toJSString(String { setImageDataSource }).get(), nullptr, nullptr, 0, &exception);
    JSObjectRef functionObject = function && !exception ? JSValueToObject(context, function, &exception) : nullptr;
    if (!functionObject)
        return JSValueMakeUndefined(context);
    JSValueRef arguments[] = { imageData, JSValueMakeString(context, toJSString(imageType).get()) };
    JSValueRef result = JSObjectCallAsFunction(context, functionObject, nullptr, std::size(arguments), arguments, &exception);
    return result ? result : JSValueMakeUndefined(context);
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
