// SPDX-License-Identifier: MIT
// Queue execution and the queue worker. Included by osvgpu_vulkan_icd.cpp
// before vkQueueSubmit.
//
// A submission that holds only compute and synchronization commands (see
// worker_stream) executes on a worker thread: vkQueueSubmit returns while the
// queue still has work, so fences, events, vkQueueWaitIdle and vkDeviceWaitIdle
// have something to report and to wait for. Every other submission executes on
// the calling thread, as before.
//
// There is at most one submission in flight. The next vkQueueSubmit joins the
// worker before it looks at any queue state, and vkDestroyDevice joins it before
// it releases anything, so submission order, semaphore state and the single
// owner of the WDDM command buffer are what they were. The worker holds
// queue_busy until it has retired the submission.
//
// Execution calls no application allocator: an implementation may call one only
// on the thread of the API command that causes the call. The submission's
// bookkeeping uses the C heap.
//
// A failure after vkQueueSubmit has returned loses the device; the waits and
// status queries then report VK_ERROR_DEVICE_LOST.

#ifdef OSVGPU_WDDM_FIXTURE
// The fixtures inspect memory and packets as soon as vkQueueSubmit returns, so
// the worker is off there unless a test turns it on.
static bool fixture_queue_worker;
extern "C" void osvgpu_vulkan_fixture_use_queue_worker(int enabled)
{
    fixture_queue_worker = enabled != 0;
}
#endif

static bool queue_worker_enabled()
{
#ifdef OSVGPU_WDDM_FIXTURE
    return fixture_queue_worker;
#else
    return true;
#endif
}

// True if every command of the buffer may execute on the worker. "dispatches"
// becomes true if any of them is a dispatch.
static bool worker_stream(const VkCommandBuffer buffer, bool &dispatches)
{
    for (const VkRecordedCommand *command = buffer->commands; command;
         command = command->next) {
        switch (command->type) {
        case osvgpu_recorded_command_type::dispatch:
            dispatches = true;
            break;
        case osvgpu_recorded_command_type::bind_pipeline:
        case osvgpu_recorded_command_type::bind_descriptor_sets:
            if (command->bind_point != VK_PIPELINE_BIND_POINT_COMPUTE) return false;
            break;
        case osvgpu_recorded_command_type::barrier:
        case osvgpu_recorded_command_type::set_event:
        case osvgpu_recorded_command_type::reset_event:
        case osvgpu_recorded_command_type::wait_events:
            break;
        case osvgpu_recorded_command_type::execute:
            for (uint32_t i = 0; i < command->secondary_count; ++i)
                if (!worker_stream(command->secondary_buffers[i], dispatches))
                    return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

// A submission without a dispatch has no GPU work and stays on the caller.
static bool worker_submission(uint32_t count, const VkSubmitInfo *submits)
{
    bool dispatches = false;
    for (uint32_t i = 0; i < count; ++i)
        for (uint32_t j = 0; j < submits[i].commandBufferCount; ++j)
            if (!worker_stream(submits[i].pCommandBuffers[j], dispatches)) return false;
    return dispatches;
}

// Executes a validated and staged submission and retires it. The caller has set
// queue_busy for it and does not hold sync_lock.
static VkResult run_submission(VkDevice device, osvgpu_submission &submission)
{
    const uint32_t count = submission.inputs.initialized;
    const VkSubmitInfo *submits = submission.inputs.batches;
    // The WDDM helper returns only after its D3DKMT CPU event is observed, so
    // each batch's wait, commands, and signals can be committed in order. A
    // transport failure after work may have started is sticky device loss.
    for (uint32_t i = 0; i < count; ++i) {
        const auto &batch = submits[i];
        AcquireSRWLockExclusive(&device->sync_lock);
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j)
            find_semaphore(device, batch.pWaitSemaphores[j])->signaled = false;
        ReleaseSRWLockExclusive(&device->sync_lock);

        for (uint32_t j = 0; j < batch.commandBufferCount; ++j) {
            auto *buffer = batch.pCommandBuffers[j];
            const NTSTATUS status = execute_command_stream(device, submission, buffer);
            if (status != STATUS_SUCCESS)
                return fail_submission_after_work(device, submission);
        }
        AcquireSRWLockExclusive(&device->sync_lock);
        for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j)
            find_semaphore(device, batch.pSignalSemaphores[j])->signaled = true;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
    }

    release_submission_staging(device, submission);
    AcquireSRWLockExclusive(&device->sync_lock);
    release_submission_layouts(submission, true);
    release_submission_commands(submission, true);
    release_submit_reservations(submission);
    device->queue_busy = false;
    device->queue_deferred = false;
    WakeAllConditionVariable(&device->sync_changed);
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

struct osvgpu_queue_work {
    VkDevice device;
    osvgpu_submission *submission;
};

static DWORD WINAPI queue_worker_thread(void *argument)
{
    auto *work = static_cast<osvgpu_queue_work *>(argument);
    // A failure is reported through the lost device.
    run_submission(work->device, *work->submission);
    delete work->submission;
    delete work;
    return 0;
}

// Hands the submission and its ownership to the worker. False leaves both with
// the caller. The previous worker has been joined.
static bool start_queue_worker(VkDevice device, osvgpu_submission *submission)
{
    auto *work = new (std::nothrow) osvgpu_queue_work{device, submission};
    if (!work) return false;
    AcquireSRWLockExclusive(&device->sync_lock);
    device->queue_deferred = true;
    ReleaseSRWLockExclusive(&device->sync_lock);
    device->queue_worker = CreateThread(nullptr, 0, queue_worker_thread, work, 0, nullptr);
    if (device->queue_worker) return true;
    AcquireSRWLockExclusive(&device->sync_lock);
    device->queue_deferred = false;
    ReleaseSRWLockExclusive(&device->sync_lock);
    delete work;
    return false;
}

// Waits for the worker to end. Only vkQueueSubmit and vkDestroyDevice call this:
// the application synchronizes both with every other use of the queue.
static void join_queue_worker(VkDevice device)
{
    if (!device->queue_worker) return;
    WaitForSingleObject(device->queue_worker, INFINITE);
    CloseHandle(device->queue_worker);
    device->queue_worker = nullptr;
}
