#pragma once

#include "DocumentSnapshot.h"

#include <QByteArray>
#include <QString>

namespace editor::io {

enum class DocumentIoStatus {
    Ok,
    FormatError, // 文件损坏、版本不支持或字段非法。
    IoError      // 文件读写失败或图片编码失败。
};

struct DocumentIoResult {
    DocumentIoStatus status = DocumentIoStatus::Ok;
    QString errorMessage;
    bool ok() const { return status == DocumentIoStatus::Ok; }
};

struct DocumentLoadResult {
    DocumentIoResult result;
    data::DocumentSnapshot snapshot;
};

// 将文档快照序列化为工程包字节流（ZIP：document.json + media/*.png）。
// 同一快照输出完全一致，便于测试比对。
QByteArray serializeDocument(const data::DocumentSnapshot& doc,
                             DocumentIoResult* result = nullptr);

// 从工程包字节流还原文档快照（仅校验容器格式与字段类型，语义校验由 Document::fromSnapshot 完成）。
DocumentLoadResult deserializeDocument(const QByteArray& bytes);

// 原子写入工程文件（QSaveFile）。
DocumentIoResult saveDocument(const data::DocumentSnapshot& doc,
                              const QString& filePath);

// 读取并解析工程文件。
DocumentLoadResult loadDocument(const QString& filePath);

} // namespace editor::io
