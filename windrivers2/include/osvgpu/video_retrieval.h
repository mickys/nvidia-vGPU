/* SPDX-License-Identifier: MIT */
#pragma once

enum osvgpu_video_retrieval_form {
    OSVGPU_VIDEO_TABLE_OUTPUT = 1u,
    OSVGPU_VIDEO_TABLE_INPUT = 2u,
    OSVGPU_VIDEO_TABLE_INPUT_RESERVED = 4u,
    OSVGPU_VIDEO_TABLE_REJECTED = 8u
};
