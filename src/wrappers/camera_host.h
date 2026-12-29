// SPDX-License-Identifier: GPL-3.0-or-later

// The phone's cameras, in the session's host: pictures of the PC's webcam for iDroid's capture
// provider in iOS (guest/camera), which asks for them at the devices /dev/idroid-camera-*. The
// webcam is open only while a program in iOS looks through the camera.
#pragma once
#include <string>

namespace idw::camera_host {

// Whether the provider is in the system. Then iOS has a camera, also while it is switched off: a program
// looks for cameras once, and would not find one that comes later.
bool installed(const std::wstring& root);
// Whether there are pictures says base/camera_choice.h.
bool start(const std::wstring& root);
// The choice is another one now. The camera service starts anew, as iOS does it itself whenever a
// program asks for the camera, so that no old picture stays.
void choice_changed();

}  // namespace idw::camera_host
