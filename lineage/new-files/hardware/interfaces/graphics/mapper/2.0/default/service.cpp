/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// hws10101u: AOSP only ships the mapper's passthrough implementation; no
// generic service binary exists. This registers the passthrough IMapper as
// android.hardware.graphics.mapper@2.0::IMapper/default so SurfaceFlinger's
// GraphicBufferAllocator (Gralloc2) can allocate buffers via gralloc.default.

#define LOG_TAG "android.hardware.graphics.mapper@2.0-service"

#include <android/hardware/graphics/mapper/2.0/IMapper.h>

#include <hidl/LegacySupport.h>

using android::hardware::defaultPassthroughServiceImplementation;
using android::hardware::graphics::mapper::V2_0::IMapper;

int main() {
    return defaultPassthroughServiceImplementation<IMapper>();
}
