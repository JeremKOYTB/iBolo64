// SPDX-License-Identifier: GPL-3.0-or-later

// Whether iOS has a camera: the file "camera" beside a system's root says "on" for the PC's webcam
// or "test" for a test picture. Without it iOS gets no pictures. ikernel reads it while a program looks
// through the camera.
#pragma once
#include <string>

#include "base/beside_root.h"

namespace idw::camera_choice {

enum class Camera { kOff, kWebcam, kTestPicture };
inline constexpr wchar_t kFile[] = L"camera";

inline Camera read(const std::wstring& root) {
  const std::string text = beside_root::read(root, kFile);
  return text == "on" ? Camera::kWebcam : text == "test" ? Camera::kTestPicture : Camera::kOff;
}
inline bool write(const std::wstring& root, Camera camera) {
  return beside_root::write(root, kFile, camera == Camera::kWebcam ? "on" : camera == Camera::kTestPicture ? "test" : "");
}

}  // namespace idw::camera_choice
