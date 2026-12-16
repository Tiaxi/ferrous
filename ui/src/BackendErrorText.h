// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QJsonArray>
#include <QJsonObject>

namespace BackendErrorText {

QString message(const QJsonObject &text, const QString &subject);
QString scan(const QJsonArray &messages);

} // namespace BackendErrorText
