// SPDX-License-Identifier: GPL-3.0-or-later

// Darwin's errno values, with iDroid's names (kernel/darwin.h).
#pragma once

namespace idroid::darwin {

enum : int {
  EPERM_ = 1, ENOENT_ = 2, ESRCH_ = 3, EINTR_ = 4, EBADF_ = 9, ECHILD_ = 10, ENOMEM_ = 12, EFAULT_ = 14,
  EEXIST_ = 17, EINVAL_ = 22, EMFILE_ = 24, EAGAIN_ = 35, EINPROGRESS_ = 36, ENOTSUP_ = 45, ETIMEDOUT_ = 60,
  ENOSYS_ = 78,
};

}  // namespace idroid::darwin
