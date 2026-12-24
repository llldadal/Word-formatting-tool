#include "DocumentStorage.h"
#include "ZipWriter.h"

#include <QBuffer>
#include <QColor>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <vector>

namespace editor::io {
namespace {

constexpr int kFormatVersion = 1;
const QString kManifestName = QStringLiteral("document.json");

DocumentIoResult fail(DocumentIoStatus status, const QString& message)
{
    return {status, message};
}

// ---------- 枚举编解码 ----------

QString containerTypeToString(data::ContainerType type)
{
    switch (type) {
    case data::ContainerType::Text: return QStringLiteral("Text");
    case data::ContainerType::Image: return QStringLiteral("Image");
    case data::ContainerType::Group: return QStringLiteral("Group");
    }
    return QStringLiteral("Group");
}

bool parseContainerType(const QString& value, data::ContainerType* out)
{
    if (value == QStringLiteral("Text")) { *out = data::ContainerType::Text; return true; }
    if (value == QStringLiteral("Image")) { *out = data::ContainerType::Image; return true; }
    if (value == QStringLiteral("Group")) { *out = data::ContainerType::Group; return true; }
    return false;
}

QString placementToString(data::PlacementMode mode)
{
    switch (mode) {
    case data::PlacementMode::Flow: return QStringLiteral("Flow");
    case data::PlacementMode::Floating: return QStringLiteral("Floating");
    }
    return QStringLiteral("Flow");
}

bool parsePlacement(const QString& value, data::PlacementMode* out)
{
    if (value == QStringLiteral("Flow")) { *out = data::PlacementMode::Flow; return true; }
    if (value == QStringLiteral("Floating")) { *out = data::PlacementMode::Floating; return true; }
    return false;
}

QString roleToString(data::ParagraphRole role)
{
    switch (role) {
    case data::ParagraphRole::Body: return QStringLiteral("Body");
    case data::ParagraphRole::Title: return QStringLiteral("Title");
    case data::ParagraphRole::Heading: return QStringLiteral("Heading");
    }
    return QStringLiteral("Body");
}

bool parseRole(const QString& value, data::ParagraphRole* out)
{
    if (value == QStringLiteral("Body")) { *out = data::ParagraphRole::Body; return true; }
    if (value == QStringLiteral("Title")) { *out = data::ParagraphRole::Title; return true; }
    if (value == QStringLiteral("Heading")) { *out = data::ParagraphRole::Heading; return true; }
    return false;
}

QString alignmentToString(data::ParagraphAlignment alignment)
{
    switch (alignment) {
    case data::ParagraphAlignment::Left: return QStringLiteral("Left");
    case data::ParagraphAlignment::Center: return QStringLiteral("Center");
    case data::ParagraphAlignment::Right: return QStringLiteral("Right");
    case data::ParagraphAlignment::Justify: return QStringLiteral("Justify");
    }
    return QStringLiteral("Left");
}

bool parseAlignment(const QString& value, data::ParagraphAlignment* out)
{
    if (value == QStringLiteral("Left")) { *out = data::ParagraphAlignment::Left; return true; }
    if (value == QStringLiteral("Center")) { *out = data::ParagraphAlignment::Center; return true; }
    if (value == QStringLiteral("Right")) { *out = data::ParagraphAlignment::Right; return true; }
    if (value == QStringLiteral("Justify")) { *out = data::ParagraphAlignment::Justify; return true; }
    return false;
}

// ---------- JSON 序列化 ----------

QJsonObject marginsToJson(const QMarginsF& m)
{
    return QJsonObject{
        {QStringLiteral("left"), m.left()},
        {QStringLiteral("top"), m.top()},
        {QStringLiteral("right"), m.right()},
        {QStringLiteral("bottom"), m.bottom()}
    };
}

QJsonObject rangeToJson(const data::TextRange& r)
{
    return QJsonObject{
        {QStringLiteral("start"), r.start},
        {QStringLiteral("end"), r.end}
    };
}

QJsonObject textStyleToJson(const data::TextStyle& s)
{
    return QJsonObject{
        {QStringLiteral("fontFamily"), s.fontFamily},
        {QStringLiteral("fontSizePt"), s.fontSizePt},
        {QStringLiteral("color"), s.color.name(QColor::HexArgb)},
        {QStringLiteral("bold"), s.bold},
        {QStringLiteral("italic"), s.italic},
        {QStringLiteral("underline"), s.underline}
    };
}

QJsonObject textStyleOverrideToJson(const data::TextStyleOverride& o)
{
    QJsonObject obj;
    if (o.fontFamily) obj.insert(QStringLiteral("fontFamily"), *o.fontFamily);
    if (o.fontSizePt) obj.insert(QStringLiteral("fontSizePt"), *o.fontSizePt);
    if (o.color) obj.insert(QStringLiteral("color"), o.color->name(QColor::HexArgb));
    if (o.bold) obj.insert(QStringLiteral("bold"), *o.bold);
    if (o.italic) obj.insert(QStringLiteral("italic"), *o.italic);
    if (o.underline) obj.insert(QStringLiteral("underline"), *o.underline);
    return obj;
}

QJsonObject paragraphFormatToJson(const data::ParagraphFormat& f)
{
    return QJsonObject{
        {QStringLiteral("alignment"), alignmentToString(f.alignment)},
        {QStringLiteral("leftIndent"), f.leftIndent},
        {QStringLiteral("rightIndent"), f.rightIndent},
        {QStringLiteral("firstLineIndent"), f.firstLineIndent},
        {QStringLiteral("lineHeight"), f.lineHeight},
        {QStringLiteral("spaceBefore"), f.spaceBefore},
        {QStringLiteral("spaceAfter"), f.spaceAfter}
    };
}

QJsonObject geometryToJson(const data::ContainerGeometry& g)
{
    return QJsonObject{
        {QStringLiteral("x"), g.position.x()},
        {QStringLiteral("y"), g.position.y()},
        {QStringLiteral("width"), g.width},
        {QStringLiteral("minimumHeight"), g.minimumHeight},
        {QStringLiteral("padding"), marginsToJson(g.padding)},
        {QStringLiteral("margin"), marginsToJson(g.margin)}
    };
}

QJsonObject textContentToJson(const data::TextContent& t)
{
    QJsonArray paragraphs;
    for (const auto& p : t.paragraphs) {
        paragraphs.append(QJsonObject{
            {QStringLiteral("range"), rangeToJson(p.range)},
            {QStringLiteral("role"), roleToString(p.role)},
            {QStringLiteral("headingLevel"), p.headingLevel},
            {QStringLiteral("format"), paragraphFormatToJson(p.format)},
            {QStringLiteral("defaultStyle"), textStyleOverrideToJson(p.defaultStyle)}
        });
    }
    QJsonArray spans;
    for (const auto& sp : t.formatSpans) {
        spans.append(QJsonObject{
            {QStringLiteral("range"), rangeToJson(sp.range)},
            {QStringLiteral("style"), textStyleOverrideToJson(sp.style)}
        });
    }
    return QJsonObject{
        {QStringLiteral("content"), t.text},
        {QStringLiteral("defaultStyle"), textStyleToJson(t.defaultStyle)},
        {QStringLiteral("paragraphs"), paragraphs},
        {QStringLiteral("formatSpans"), spans}
    };
}

QJsonObject nodeToJson(const data::ContainerNode& node)
{
    QJsonObject obj{
        {QStringLiteral("id"), node.id},
        {QStringLiteral("type"), containerTypeToString(node.type)},
        {QStringLiteral("placement"), placementToString(node.placement)},
        {QStringLiteral("geometry"), geometryToJson(node.geometry)}
    };
    if (node.type == data::ContainerType::Text) {
        obj.insert(QStringLiteral("text"), textContentToJson(node.text));
    } else if (node.type == data::ContainerType::Image) {
        obj.insert(QStringLiteral("image"), QJsonObject{
            {QStringLiteral("resourceId"), node.image.resourceId},
            {QStringLiteral("width"), node.image.displaySize.width()},
            {QStringLiteral("height"), node.image.displaySize.height()}
        });
    }
    if (!node.children.empty()) {
        QJsonArray children;
        for (const auto& child : node.children)
            children.append(nodeToJson(child));
        obj.insert(QStringLiteral("children"), children);
    }
    return obj;
}

// ---------- JSON 反序列化 ----------

bool readFiniteDouble(const QJsonObject& obj, const QString& key, qreal* out, QString* error,
                      bool required = true)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd()) {
        if (!required) return true;
        *error = QStringLiteral("缺少数值字段：%1").arg(key);
        return false;
    }
    if (!it->isDouble()) {
        *error = QStringLiteral("字段不是数值：%1").arg(key);
        return false;
    }
    const qreal v = it->toDouble();
    if (!std::isfinite(v)) {
        *error = QStringLiteral("字段数值非法：%1").arg(key);
        return false;
    }
    *out = v;
    return true;
}

bool readInt(const QJsonObject& obj, const QString& key, int* out, QString* error)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd() || !it->isDouble()) {
        *error = QStringLiteral("缺少整数字段：%1").arg(key);
        return false;
    }
    const double v = it->toDouble();
    if (!std::isfinite(v) || std::floor(v) != v) {
        *error = QStringLiteral("字段不是整数：%1").arg(key);
        return false;
    }
    *out = static_cast<int>(v);
    return true;
}

bool readString(const QJsonObject& obj, const QString& key, QString* out, QString* error)
{
    const auto it = obj.constFind(key);
    if (it == obj.constEnd() || !it->isString()) {
        *error = QStringLiteral("缺少文本字段：%1").arg(key);
        return false;
    }
    *out = it->toString();
    return true;
}

bool readMargins(const QJsonValue& val, QMarginsF* out, QString* error)
{
    if (!val.isObject()) {
        *error = QStringLiteral("边距字段格式错误");
        return false;
    }
    const QJsonObject obj = val.toObject();
    qreal l = 0, t = 0, r = 0, b = 0;
    if (!readFiniteDouble(obj, QStringLiteral("left"), &l, error)
        || !readFiniteDouble(obj, QStringLiteral("top"), &t, error)
        || !readFiniteDouble(obj, QStringLiteral("right"), &r, error)
        || !readFiniteDouble(obj, QStringLiteral("bottom"), &b, error))
        return false;
    *out = QMarginsF(l, t, r, b);
    return true;
}

bool readRange(const QJsonValue& val, data::TextRange* out, QString* error)
{
    if (!val.isObject()) {
        *error = QStringLiteral("文本范围格式错误");
        return false;
    }
    const QJsonObject obj = val.toObject();
    return readInt(obj, QStringLiteral("start"), &out->start, error)
        && readInt(obj, QStringLiteral("end"), &out->end, error);
}

bool readColor(const QString& text, QColor* out, QString* error)
{
    const QColor c = QColor::fromString(text);
    if (!c.isValid()) {
        *error = QStringLiteral("颜色格式非法：%1").arg(text);
        return false;
    }
    *out = c;
    return true;
}

bool readTextStyle(const QJsonValue& val, data::TextStyle* out, QString* error)
{
    if (!val.isObject()) {
        *error = QStringLiteral("字符样式格式错误");
        return false;
    }
    const QJsonObject obj = val.toObject();
    QString colorStr;
    if (!readString(obj, QStringLiteral("fontFamily"), &out->fontFamily, error)
        || !readFiniteDouble(obj, QStringLiteral("fontSizePt"), &out->fontSizePt, error)
        || !readString(obj, QStringLiteral("color"), &colorStr, error)
        || !readColor(colorStr, &out->color, error))
        return false;
    if (!obj.value(QStringLiteral("bold")).isBool()
        || !obj.value(QStringLiteral("italic")).isBool()
        || !obj.value(QStringLiteral("underline")).isBool()) {
        *error = QStringLiteral("字符样式布尔字段格式错误");
        return false;
    }
    out->bold = obj.value(QStringLiteral("bold")).toBool();
    out->italic = obj.value(QStringLiteral("italic")).toBool();
    out->underline = obj.value(QStringLiteral("underline")).toBool();
    return true;
}

bool readTextStyleOverride(const QJsonValue& val, data::TextStyleOverride* out, QString* error)
{
    if (val.isUndefined()) return true;
    if (!val.isObject()) {
        *error = QStringLiteral("局部样式覆盖格式错误");
        return false;
    }
    const QJsonObject obj = val.toObject();
    if (obj.contains(QStringLiteral("fontFamily"))) {
        if (!obj.value(QStringLiteral("fontFamily")).isString()) {
            *error = QStringLiteral("局部字体名不是文本");
            return false;
        }
        out->fontFamily = obj.value(QStringLiteral("fontFamily")).toString();
    }
    if (obj.contains(QStringLiteral("fontSizePt"))) {
        qreal sz = 0;
        if (!readFiniteDouble(obj, QStringLiteral("fontSizePt"), &sz, error)) return false;
        out->fontSizePt = sz;
    }
    if (obj.contains(QStringLiteral("color"))) {
        QString colorStr;
        QColor c;
        if (!readString(obj, QStringLiteral("color"), &colorStr, error)
            || !readColor(colorStr, &c, error))
            return false;
        out->color = c;
    }
    const auto readOptBool = [&](const QString& key, std::optional<bool>* target) -> bool {
        if (!obj.contains(key)) return true;
        if (!obj.value(key).isBool()) {
            *error = QStringLiteral("局部样式布尔字段格式错误：%1").arg(key);
            return false;
        }
        *target = obj.value(key).toBool();
        return true;
    };
    return readOptBool(QStringLiteral("bold"), &out->bold)
        && readOptBool(QStringLiteral("italic"), &out->italic)
        && readOptBool(QStringLiteral("underline"), &out->underline);
}

bool readParagraphFormat(const QJsonValue& val, data::ParagraphFormat* out, QString* error)
{
    if (!val.isObject()) {
        *error = QStringLiteral("段落格式对象错误");
        return false;
    }
    const QJsonObject obj = val.toObject();
    QString alignStr;
    if (!readString(obj, QStringLiteral("alignment"), &alignStr, error)
        || !parseAlignment(alignStr, &out->alignment)) {
        if (error->isEmpty()) *error = QStringLiteral("未知段落对齐方式：%1").arg(alignStr);
        return false;
    }
    return readFiniteDouble(obj, QStringLiteral("leftIndent"), &out->leftIndent, error)
        && readFiniteDouble(obj, QStringLiteral("rightIndent"), &out->rightIndent, error)
        && readFiniteDouble(obj, QStringLiteral("firstLineIndent"), &out->firstLineIndent, error)
        && readFiniteDouble(obj, QStringLiteral("lineHeight"), &out->lineHeight, error)
        && readFiniteDouble(obj, QStringLiteral("spaceBefore"), &out->spaceBefore, error)
        && readFiniteDouble(obj, QStringLiteral("spaceAfter"), &out->spaceAfter, error);
}

bool readGeometry(const QJsonValue& val, data::ContainerGeometry* out, QString* error)
{
    if (!val.isObject()) {
        *error = QStringLiteral("容器几何格式错误");
        return false;
    }
    const QJsonObject obj = val.toObject();
    qreal x = 0, y = 0;
    if (!readFiniteDouble(obj, QStringLiteral("x"), &x, error)
        || !readFiniteDouble(obj, QStringLiteral("y"), &y, error)
        || !readFiniteDouble(obj, QStringLiteral("width"), &out->width, error)
        || !readFiniteDouble(obj, QStringLiteral("minimumHeight"), &out->minimumHeight, error)
        || !readMargins(obj.value(QStringLiteral("padding")), &out->padding, error)
        || !readMargins(obj.value(QStringLiteral("margin")), &out->margin, error))
        return false;
    out->position = QPointF(x, y);
    return true;
}

bool readTextContent(const QJsonValue& val, data::TextContent* out, QString* error)
{
    if (!val.isObject()) {
        *error = QStringLiteral("文本内容格式错误");
        return false;
    }
    const QJsonObject obj = val.toObject();
    if (!readString(obj, QStringLiteral("content"), &out->text, error)
        || !readTextStyle(obj.value(QStringLiteral("defaultStyle")), &out->defaultStyle, error))
        return false;

    const QJsonValue parasVal = obj.value(QStringLiteral("paragraphs"));
    if (!parasVal.isArray()) {
        *error = QStringLiteral("段落数组格式错误");
        return false;
    }
    for (const QJsonValue& item : parasVal.toArray()) {
        if (!item.isObject()) {
            *error = QStringLiteral("段落项格式错误");
            return false;
        }
        const QJsonObject pObj = item.toObject();
        data::ParagraphInfo info;
        QString roleStr;
        if (!readRange(pObj.value(QStringLiteral("range")), &info.range, error)
            || !readString(pObj, QStringLiteral("role"), &roleStr, error)
            || !parseRole(roleStr, &info.role)) {
            if (error->isEmpty()) *error = QStringLiteral("未知段落角色：%1").arg(roleStr);
            return false;
        }
        if (!readInt(pObj, QStringLiteral("headingLevel"), &info.headingLevel, error)
            || !readParagraphFormat(pObj.value(QStringLiteral("format")), &info.format, error)
            || !readTextStyleOverride(pObj.value(QStringLiteral("defaultStyle")), &info.defaultStyle, error))
            return false;
        out->paragraphs.push_back(std::move(info));
    }

    const QJsonValue spansVal = obj.value(QStringLiteral("formatSpans"));
    if (!spansVal.isArray()) {
        *error = QStringLiteral("格式区间数组格式错误");
        return false;
    }
    for (const QJsonValue& item : spansVal.toArray()) {
        if (!item.isObject()) {
            *error = QStringLiteral("格式区间项格式错误");
            return false;
        }
        const QJsonObject sObj = item.toObject();
        data::TextFormatSpan span;
        if (!readRange(sObj.value(QStringLiteral("range")), &span.range, error)
            || !readTextStyleOverride(sObj.value(QStringLiteral("style")), &span.style, error))
            return false;
        out->formatSpans.push_back(std::move(span));
    }
    return true;
}

bool readNode(const QJsonValue& val, data::ContainerNode* out, QString* error)
{
    if (!val.isObject()) {
        *error = QStringLiteral("容器节点格式错误");
        return false;
    }
    const QJsonObject obj = val.toObject();
    QString typeStr;
    QString placementStr;
    if (!readString(obj, QStringLiteral("id"), &out->id, error)
        || !readString(obj, QStringLiteral("type"), &typeStr, error)
        || !parseContainerType(typeStr, &out->type)) {
        if (error->isEmpty()) *error = QStringLiteral("未知容器类型：%1").arg(typeStr);
        return false;
    }
    if (!readString(obj, QStringLiteral("placement"), &placementStr, error)
        || !parsePlacement(placementStr, &out->placement)) {
        if (error->isEmpty()) *error = QStringLiteral("未知摆放模式：%1").arg(placementStr);
        return false;
    }
    if (!readGeometry(obj.value(QStringLiteral("geometry")), &out->geometry, error))
        return false;

    if (out->type == data::ContainerType::Text) {
        if (!readTextContent(obj.value(QStringLiteral("text")), &out->text, error))
            return false;
    } else if (out->type == data::ContainerType::Image) {
        const QJsonValue imgVal = obj.value(QStringLiteral("image"));
        if (!imgVal.isObject()) {
            *error = QStringLiteral("图片节点缺少 image 字段");
            return false;
        }
        const QJsonObject imgObj = imgVal.toObject();
        qreal w = 0, h = 0;
        if (!readString(imgObj, QStringLiteral("resourceId"), &out->image.resourceId, error)
            || !readFiniteDouble(imgObj, QStringLiteral("width"), &w, error)
            || !readFiniteDouble(imgObj, QStringLiteral("height"), &h, error))
            return false;
        out->image.displaySize = QSizeF(w, h);
    }

    if (obj.contains(QStringLiteral("children"))) {
        const QJsonValue childrenVal = obj.value(QStringLiteral("children"));
        if (!childrenVal.isArray()) {
            *error = QStringLiteral("子节点字段不是数组");
            return false;
        }
        for (const QJsonValue& childVal : childrenVal.toArray()) {
            data::ContainerNode child;
            if (!readNode(childVal, &child, error))
                return false;
            out->children.push_back(std::move(child));
        }
    }
    return true;
}

bool readRevision(const QJsonValue& val, quint64* out, QString* error)
{
    if (val.isString()) {
        bool ok = false;
        const quint64 rev = val.toString().toULongLong(&ok);
        if (!ok || rev == 0) {
            *error = QStringLiteral("文档版本号非法");
            return false;
        }
        *out = rev;
        return true;
    }
    if (val.isDouble()) {
        const double v = val.toDouble();
        if (!std::isfinite(v) || v < 1 || std::floor(v) != v) {
            *error = QStringLiteral("文档版本号非法");
            return false;
        }
        *out = static_cast<quint64>(v);
        return true;
    }
    *error = QStringLiteral("缺少文档版本号");
    return false;
}

} // namespace

QByteArray serializeDocument(const data::DocumentSnapshot& doc, DocumentIoResult* result)
{
    QStringList resourceIds = doc.resources.keys();
    std::sort(resourceIds.begin(), resourceIds.end());

    std::vector<zip::ZipEntry> mediaEntries;
    mediaEntries.reserve(static_cast<std::size_t>(resourceIds.size()));
    QJsonArray resourcesJson;
    for (int i = 0; i < resourceIds.size(); ++i) {
        const data::ResourceId& id = resourceIds[i];
        const QImage img = doc.resources.value(id);
        if (img.isNull()) {
            if (result) *result = fail(DocumentIoStatus::IoError, QStringLiteral("图片资源为空：%1").arg(id));
            return {};
        }
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        if (!img.save(&buffer, "PNG")) {
            if (result) *result = fail(DocumentIoStatus::IoError, QStringLiteral("图片资源编码失败：%1").arg(id));
            return {};
        }
        const QString entryPath = QStringLiteral("media/image%1.png").arg(i + 1);
        mediaEntries.push_back({entryPath, png});
        resourcesJson.append(QJsonObject{
            {QStringLiteral("id"), id},
            {QStringLiteral("path"), entryPath}
        });
    }

    const QJsonObject manifest{
        {QStringLiteral("formatVersion"), kFormatVersion},
        {QStringLiteral("revision"), QString::number(doc.revision)},
        {QStringLiteral("page"), QJsonObject{
            {QStringLiteral("width"), doc.page.size.width()},
            {QStringLiteral("height"), doc.page.size.height()},
            {QStringLiteral("margins"), marginsToJson(doc.page.margins)}
        }},
        {QStringLiteral("resources"), resourcesJson},
        {QStringLiteral("root"), nodeToJson(doc.root)}
    };

    std::vector<zip::ZipEntry> entries;
    entries.reserve(1 + mediaEntries.size());
    entries.push_back({kManifestName, QJsonDocument(manifest).toJson(QJsonDocument::Compact)});
    for (auto& entry : mediaEntries)
        entries.push_back(std::move(entry));

    if (result) *result = {};
    return zip::buildStoreArchive(entries);
}

DocumentLoadResult deserializeDocument(const QByteArray& bytes)
{
    DocumentLoadResult out;
    const QStringList zipIssues = zip::verifyArchive(bytes);
    if (!zipIssues.isEmpty()) {
        out.result = fail(DocumentIoStatus::FormatError,
                          QStringLiteral("工程文件包结构损坏：%1").arg(zipIssues.join(QStringLiteral("; "))));
        return out;
    }

    QByteArray manifestBytes;
    QStringList extractIssues;
    if (!zip::extractEntry(bytes, kManifestName, &manifestBytes, &extractIssues)) {
        out.result = fail(DocumentIoStatus::FormatError,
                          QStringLiteral("工程文件缺少 %1").arg(kManifestName));
        return out;
    }

    QJsonParseError parseError;
    const QJsonDocument jsonDoc = QJsonDocument::fromJson(manifestBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !jsonDoc.isObject()) {
        out.result = fail(DocumentIoStatus::FormatError,
                          QStringLiteral("工程清单 JSON 解析失败：%1").arg(parseError.errorString()));
        return out;
    }

    const QJsonObject rootObj = jsonDoc.object();
    QString error;
    int version = 0;
    if (!readInt(rootObj, QStringLiteral("formatVersion"), &version, &error)) {
        out.result = fail(DocumentIoStatus::FormatError, error);
        return out;
    }
    if (version != kFormatVersion) {
        out.result = fail(DocumentIoStatus::FormatError,
                          QStringLiteral("不支持的工程文件版本：%1").arg(version));
        return out;
    }

    data::DocumentSnapshot snapshot;
    if (!readRevision(rootObj.value(QStringLiteral("revision")), &snapshot.revision, &error)) {
        out.result = fail(DocumentIoStatus::FormatError, error);
        return out;
    }

    const QJsonValue pageVal = rootObj.value(QStringLiteral("page"));
    if (!pageVal.isObject()) {
        out.result = fail(DocumentIoStatus::FormatError, QStringLiteral("缺少页面设置"));
        return out;
    }
    const QJsonObject pageObj = pageVal.toObject();
    qreal pageW = 0, pageH = 0;
    if (!readFiniteDouble(pageObj, QStringLiteral("width"), &pageW, &error)
        || !readFiniteDouble(pageObj, QStringLiteral("height"), &pageH, &error)
        || !readMargins(pageObj.value(QStringLiteral("margins")), &snapshot.page.margins, &error)) {
        out.result = fail(DocumentIoStatus::FormatError, error);
        return out;
    }
    snapshot.page.size = QSizeF(pageW, pageH);

    const QJsonValue resourcesVal = rootObj.value(QStringLiteral("resources"));
    if (!resourcesVal.isArray()) {
        out.result = fail(DocumentIoStatus::FormatError, QStringLiteral("缺少图片资源清单"));
        return out;
    }
    for (const QJsonValue& item : resourcesVal.toArray()) {
        if (!item.isObject()) {
            out.result = fail(DocumentIoStatus::FormatError, QStringLiteral("图片资源项格式错误"));
            return out;
        }
        const QJsonObject rObj = item.toObject();
        QString id;
        QString entryPath;
        if (!readString(rObj, QStringLiteral("id"), &id, &error)
            || !readString(rObj, QStringLiteral("path"), &entryPath, &error)) {
            out.result = fail(DocumentIoStatus::FormatError, error);
            return out;
        }
        QByteArray imgBytes;
        QStringList imgIssues;
        if (!zip::extractEntry(bytes, entryPath, &imgBytes, &imgIssues)) {
            out.result = fail(DocumentIoStatus::FormatError,
                              QStringLiteral("工程文件缺少图片条目：%1").arg(entryPath));
            return out;
        }
        const QImage image = QImage::fromData(imgBytes, "PNG");
        if (image.isNull()) {
            out.result = fail(DocumentIoStatus::FormatError,
                              QStringLiteral("无法解码图片资源：%1").arg(id));
            return out;
        }
        snapshot.resources.insert(id, image);
    }

    if (!readNode(rootObj.value(QStringLiteral("root")), &snapshot.root, &error)) {
        out.result = fail(DocumentIoStatus::FormatError, error);
        return out;
    }

    out.snapshot = std::move(snapshot);
    return out;
}

DocumentIoResult saveDocument(const data::DocumentSnapshot& doc, const QString& filePath)
{
    DocumentIoResult serResult;
    const QByteArray bytes = serializeDocument(doc, &serResult);
    if (!serResult.ok())
        return serResult;

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
        return fail(DocumentIoStatus::IoError,
                    QStringLiteral("无法打开保存文件：%1（%2）").arg(filePath, file.errorString()));
    if (file.write(bytes) != bytes.size() || !file.commit())
        return fail(DocumentIoStatus::IoError,
                    QStringLiteral("写入保存文件失败：%1（%2）").arg(filePath, file.errorString()));
    return {};
}

DocumentLoadResult loadDocument(const QString& filePath)
{
    DocumentLoadResult out;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        out.result = fail(DocumentIoStatus::IoError,
                          QStringLiteral("无法打开工程文件：%1（%2）").arg(filePath, file.errorString()));
        return out;
    }
    return deserializeDocument(file.readAll());
}

} // namespace editor::io
