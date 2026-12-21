/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/NonnullRefPtr.h>
#include <LibAudio/RecordStream.h>

namespace Audio {

// Records what every program plays other than Ladybird, mixed, for Audio::SYSTEM_AUDIO_DEVICE_ID.
ErrorOr<NonnullRefPtr<RecordStream>> create_system_audio_capture(SampleSpecification const&, RecordStream::RecordCallback);

}
