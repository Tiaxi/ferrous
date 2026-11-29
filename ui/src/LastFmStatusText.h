// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

#include "BinaryBridgeCodec.h"

// The Last.fm page's status line for `status`, as the backend sends it: the
// queue file's problems, then the latest status, each in its own sentence.
// Empty when there is nothing to tell. Only the values from elsewhere, such
// as a track, a path, or the system's reason, are not translated.
QString lastFmStatusText(const BinaryBridgeCodec::DecodedLastFmStatus &status);
