// SPDX-License-Identifier: MIT
//
// The private vkCmdSetEvent2, vkCmdResetEvent2 and vkCmdWaitEvents2 recorders
// and their queue execution. Included by test_vulkan_barrier2.cpp, inside its
// namespace, to use its fake KMT, device and checks. None of these commands is
// exposed, and the first section checks that.

constexpr const char *set2_command = "vkCmdSetEvent2KHR";
constexpr const char *reset2_command = "vkCmdResetEvent2KHR";
constexpr const char *wait2_command = "vkCmdWaitEvents2KHR";
constexpr VkDependencyFlags asymmetric_event_flag = 0x40;

struct Dependency {
    std::vector<VkMemoryBarrier2> memory;
    std::vector<VkBufferMemoryBarrier2> buffers;
    std::vector<VkImageMemoryBarrier2> images;
    uint32_t total() const
    { return static_cast<uint32_t>(memory.size() + buffers.size() + images.size()); }
    // Points into this object.
    VkDependencyInfo info() const
    {
        VkDependencyInfo out{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        out.memoryBarrierCount = static_cast<uint32_t>(memory.size());
        out.pMemoryBarriers = memory.data();
        out.bufferMemoryBarrierCount = static_cast<uint32_t>(buffers.size());
        out.pBufferMemoryBarriers = buffers.data();
        out.imageMemoryBarrierCount = static_cast<uint32_t>(images.size());
        out.pImageMemoryBarriers = images.data();
        return out;
    }
};

Dependency scoped(const Scope &scope)
{
    Dependency out;
    out.memory.push_back(memory2(scope));
    return out;
}
const Scope transfer_scope{S(COPY), S(COPY), A(TRANSFER_WRITE), A(TRANSFER_READ)};
const Scope blit_scope{S(BLIT), S(COPY), A(TRANSFER_WRITE), A(TRANSFER_READ)};
const Scope host_scope{S(HOST), S(COPY), A(HOST_WRITE), A(TRANSFER_READ)};
const Scope none_scope{VK_PIPELINE_STAGE_2_NONE, S(COPY), 0, A(TRANSFER_READ)};
const Scope mixed_scope{S(HOST) | S(COPY), S(COPY), A(HOST_WRITE), A(TRANSFER_READ)};
const Scope to_host_scope{S(COPY), S(HOST), A(TRANSFER_WRITE), A(HOST_READ)};

void set2(VkCommandBuffer cb, VkEvent event, const Dependency &dependency, bool khr = true)
{
    const VkDependencyInfo info = dependency.info();
    (khr ? osvgpu_vulkan_fixture_cmd_set_event2_khr :
        osvgpu_vulkan_fixture_cmd_set_event2)(cb, event, &info);
}
void reset2(VkCommandBuffer cb, VkEvent event, VkPipelineStageFlags2 stage = S(COPY),
    bool khr = true)
{
    (khr ? osvgpu_vulkan_fixture_cmd_reset_event2_khr :
        osvgpu_vulkan_fixture_cmd_reset_event2)(cb, event, stage);
}
void wait2(VkCommandBuffer cb, const std::vector<VkEvent> &events,
    const std::vector<Dependency> &dependencies, bool khr = true)
{
    std::vector<VkDependencyInfo> infos;
    for (const Dependency &item : dependencies) infos.push_back(item.info());
    (khr ? osvgpu_vulkan_fixture_cmd_wait_events2_khr :
        osvgpu_vulkan_fixture_cmd_wait_events2)(cb, static_cast<uint32_t>(events.size()),
        events.data(), infos.data());
}
void wait2(VkCommandBuffer cb, VkEvent event, const Dependency &dependency, bool khr = true)
{
    wait2(cb, std::vector<VkEvent>{event}, std::vector<Dependency>{dependency}, khr);
}

// The public event commands of a graphics device. The Windows headers define
// CreateEvent as a macro, so the members have other names.
struct Events {
    Device &device;
    PFN_vkCreateEvent create;
    PFN_vkDestroyEvent destroy;
    PFN_vkGetEventStatus status;
    PFN_vkSetEvent host_set;
    PFN_vkResetEvent host_reset;
    PFN_vkCmdSetEvent cmd_set;
    PFN_vkCmdResetEvent cmd_reset;
    PFN_vkCmdWaitEvents cmd_wait;
    std::vector<VkEvent> owned;

    explicit Events(Device &d) : device(d)
    {
        const auto gdpa =
            cast<PFN_vkGetDeviceProcAddr>(gipa(d.instance, "vkGetDeviceProcAddr"));
        create = cast<PFN_vkCreateEvent>(gdpa(d.handle, "vkCreateEvent"));
        destroy = cast<PFN_vkDestroyEvent>(gdpa(d.handle, "vkDestroyEvent"));
        status = cast<PFN_vkGetEventStatus>(gdpa(d.handle, "vkGetEventStatus"));
        host_set = cast<PFN_vkSetEvent>(gdpa(d.handle, "vkSetEvent"));
        host_reset = cast<PFN_vkResetEvent>(gdpa(d.handle, "vkResetEvent"));
        cmd_set = cast<PFN_vkCmdSetEvent>(gdpa(d.handle, "vkCmdSetEvent"));
        cmd_reset = cast<PFN_vkCmdResetEvent>(gdpa(d.handle, "vkCmdResetEvent"));
        cmd_wait = cast<PFN_vkCmdWaitEvents>(gdpa(d.handle, "vkCmdWaitEvents"));
        NEED(create && destroy && status && host_set && host_reset);
    }
    VkEvent make()
    {
        VkEventCreateInfo info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
        VkEvent out = VK_NULL_HANDLE;
        NEED(create(device.handle, &info, nullptr, &out) == VK_SUCCESS);
        return out;
    }
    bool is(VkEvent event, VkResult expected)
    { return status(device.handle, event) == expected; }
    bool set_state(VkEvent event) { return is(event, VK_EVENT_SET); }
    bool reset_state(VkEvent event) { return is(event, VK_EVENT_RESET); }
    void wait1(VkCommandBuffer cb, VkEvent event)
    {
        cmd_wait(cb, 1, &event, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, nullptr, 0, nullptr, 0, nullptr);
    }
};

// Records with "body", ends and submits. A recording failure is a failed check.
VkResult submit_recorded(Device &device, const std::function<void(VkCommandBuffer)> &body,
    const char *command, int line)
{
    VkCommandBuffer cb = device.begin();
    body(cb);
    const VkResult ended = device.EndCommandBuffer(cb);
    check(command, ended == VK_SUCCESS, "recording " + std::to_string(ended), line);
    const VkResult result = ended == VK_SUCCESS ? device.submit(cb) : ended;
    device.release(cb);
    return result;
}
#define SUBMIT(command, ...) submit_recorded(device, __VA_ARGS__, command, __LINE__)

// Records with "body" and reports what vkEndCommandBuffer says.
VkResult record_only(Device &device, const std::function<void(VkCommandBuffer)> &body,
    uint32_t *records = nullptr)
{
    VkCommandBuffer cb = device.begin();
    body(cb);
    if (records) *records = osvgpu_vulkan_fixture_record_count(cb);
    const VkResult result = device.EndCommandBuffer(cb);
    device.release(cb);
    return result;
}

void event2_not_exposed(Device &device)
{
    const auto gdpa =
        cast<PFN_vkGetDeviceProcAddr>(gipa(device.instance, "vkGetDeviceProcAddr"));
    const struct { const char *command, *name; } names[] = {
        {set2_command, "vkCmdSetEvent2KHR"}, {"vkCmdSetEvent2", "vkCmdSetEvent2"},
        {reset2_command, "vkCmdResetEvent2KHR"}, {"vkCmdResetEvent2", "vkCmdResetEvent2"},
        {wait2_command, "vkCmdWaitEvents2KHR"}, {"vkCmdWaitEvents2", "vkCmdWaitEvents2"}};
    // As not_exposed.
    const bool offered = device.kind != profile::transfer &&
        device.kind != profile::compute;
    for (const auto &item : names)
        check(item.command, !gdpa(device.handle, item.name) &&
            !gipa(device.instance, item.name) ==
                (!offered || !std::strstr(item.name, "KHR")),
            std::string("unresolved: ") + item.name + " on " + profile_name(device.kind),
            __LINE__);
}

// Events need a graphics queue here, as vkCmdSetEvent does. Both the KHR and the
// core fixture names record.
void event2_profile_gate(Device &device)
{
    Events events(device);
    const bool graphics = device.kind != profile::transfer &&
        device.kind != profile::compute;
    VkEvent event = events.make();
    for (bool khr : {true, false}) {
        const char *set_name = khr ? set2_command : "vkCmdSetEvent2";
        const char *reset_name = khr ? reset2_command : "vkCmdResetEvent2";
        const char *wait_name = khr ? wait2_command : "vkCmdWaitEvents2";
        const std::pair<const char *, std::function<void(VkCommandBuffer)>> each[] = {
            {set_name, [&](VkCommandBuffer cb) { set2(cb, event, {}, khr); }},
            {reset_name, [&](VkCommandBuffer cb) { reset2(cb, event, S(COPY), khr); }},
            {wait_name, [&](VkCommandBuffer cb) { wait2(cb, event, {}, khr); }}};
        for (const auto &item : each) {
            uint32_t records = 99;
            const VkResult result = record_only(device, item.second, &records);
            check(item.first, graphics ? result == VK_SUCCESS && records == 1 :
                    result == VK_ERROR_INITIALIZATION_FAILED && !records,
                std::string("profile gate on ") + profile_name(device.kind), __LINE__);
        }
    }
    events.destroy(device.handle, event, nullptr);
}

// A dependency of each command accepts what vkCmdPipelineBarrier2 accepts on the
// same device, except that vkCmdSetEvent2 takes no HOST stage. Each side of each
// scope is checked alone, and the exact 64-bit masks are kept.
void event2_scopes(Device &device)
{
    Events events(device);
    VkEvent event = events.make();
    unsigned set_accepted = 0, wait_accepted = 0;
    for (const Case &item : cases) {
        const Scope as_source{item.stage, S(ALL_TRANSFER), item.access, 0};
        const Scope as_destination{S(ALL_TRANSFER), item.stage, 0, item.access};
        for (const Scope &scope : {as_source, as_destination}) {
            const std::string where = std::string(item.name) +
                (&scope == &as_source ? " as source on " : " as destination on ") +
                profile_name(device.kind);
            const bool barrier = try_scope(device, scope, item.name, __LINE__) ==
                VK_SUCCESS;
            check(barrier2_command, barrier == !!(item.profiles & bit(device.kind)),
                "barrier2 reference: " + where, __LINE__);
            const bool host = (scope.src_stage | scope.dst_stage) & S(HOST);
            const Dependency dependency = scoped(scope);
            const VkDependencyInfo info = dependency.info();

            VkCommandBuffer cb = device.begin();
            set2(cb, event, dependency);
            const uint32_t set_records = osvgpu_vulkan_fixture_record_count(cb);
            const bool set_exact =
                osvgpu_vulkan_fixture_event2_dependency_matches(cb, 0, 0, &info) &&
                !osvgpu_vulkan_fixture_barrier2_record_count(cb);
            const VkResult set_result = device.EndCommandBuffer(cb);
            device.release(cb);
            const bool set_expected = barrier && !host;
            check(set2_command, set_result ==
                    (set_expected ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED),
                "result: " + where, __LINE__);
            check(set2_command, set_expected ? set_records == 1 && set_exact : !set_records,
                "one record with the exact scope, no barrier node: " + where, __LINE__);
            set_accepted += set_result == VK_SUCCESS;

            cb = device.begin();
            wait2(cb, event, dependency);
            const uint32_t wait_records = osvgpu_vulkan_fixture_record_count(cb);
            const bool wait_exact =
                osvgpu_vulkan_fixture_event2_dependency_matches(cb, 0, 0, &info) &&
                osvgpu_vulkan_fixture_barrier2_scope_matches(cb, 0, scope.src_stage,
                    scope.dst_stage, scope.src_access, scope.dst_access,
                    VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
            const VkResult wait_result = device.EndCommandBuffer(cb);
            device.release(cb);
            check(wait2_command, wait_result ==
                    (barrier ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED),
                "result: " + where, __LINE__);
            check(wait2_command, barrier ? wait_records == 2 && wait_exact : !wait_records,
                "wait node and one barrier node with the exact scope: " + where, __LINE__);
            wait_accepted += wait_result == VK_SUCCESS;
        }
    }
    std::printf("profile=%s event2-scope-sides=%u set2-accepted=%u wait2-accepted=%u\n",
        profile_name(device.kind), static_cast<unsigned>(2 * sizeof(cases) / sizeof(cases[0])),
        set_accepted, wait_accepted);
    events.destroy(device.handle, event, nullptr);
}

// vkCmdResetEvent2 takes the stages vkCmdResetEvent takes on the same device,
// NONE, and the 64-bit parts of them.
void event2_reset_stages(Device &device)
{
    Events events(device);
    NEED(events.cmd_reset);
    VkEvent event = events.make();
    const auto reset_with = [&](VkPipelineStageFlags2 stage) {
        VkCommandBuffer cb = device.begin();
        reset2(cb, event, stage);
        VkPipelineStageFlags2 held = ~0ull;
        const bool recorded = osvgpu_vulkan_fixture_event2_reset_stage(cb, 0, &held);
        const VkResult result = device.EndCommandBuffer(cb);
        device.release(cb);
        check(reset2_command, result == VK_SUCCESS ? recorded && held == stage :
                !recorded && result == VK_ERROR_INITIALIZATION_FAILED,
            "record matches the result, stage " + std::to_string(stage), __LINE__);
        return result == VK_SUCCESS;
    };
    unsigned compared = 0, accepted = 0, differences = 0;
    std::vector<VkPipelineStageFlags> legacy_stages;
    for (unsigned i = 0; i <= 16; ++i) legacy_stages.push_back(1u << i);
    legacy_stages.push_back(VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT);
    for (VkPipelineStageFlags stage : legacy_stages) {
        const bool legacy = record_only(device, [&](VkCommandBuffer cb) {
            events.cmd_reset(cb, event, stage);
        }) == VK_SUCCESS;
        const bool two = reset_with(stage);
        ++compared;
        accepted += two;
        differences += two != legacy;
    }
    check(reset2_command, !differences && accepted && accepted < compared,
        std::string("parity with vkCmdResetEvent on ") + profile_name(device.kind), __LINE__);
    CHECK(reset2_command, reset_with(VK_PIPELINE_STAGE_2_NONE));
    for (VkPipelineStageFlags2 stage : {S(COPY), S(BLIT), S(RESOLVE), S(CLEAR),
            S(INDEX_INPUT), S(VERTEX_ATTRIBUTE_INPUT), S(PRE_RASTERIZATION_SHADERS),
            S(COPY) | S(INDEX_INPUT) | S(ALL_COMMANDS)})
        check(reset2_command, reset_with(stage), "accepted " + std::to_string(stage), __LINE__);
    const VkPipelineStageFlags2 refused[] = {S(HOST), S(HOST) | S(COPY), S(COMPUTE_SHADER),
        S(TESSELLATION_CONTROL_SHADER), S(GEOMETRY_SHADER),
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, S(COPY) | (1ull << 62)};
    for (VkPipelineStageFlags2 stage : refused)
        check(reset2_command, !reset_with(stage), "refused " + std::to_string(stage), __LINE__);
    CHECK("vkCmdResetEvent2", record_only(device, [&](VkCommandBuffer cb) {
        reset2(cb, event, S(HOST), false);
    }) == VK_ERROR_INITIALIZATION_FAILED);
    std::printf("profile=%s reset2-parity-stages=%u accepted=%u differences=%u\n",
        profile_name(device.kind), compared, accepted, differences);
    events.destroy(device.handle, event, nullptr);
}

VkBufferMemoryBarrier2 buffer_part(VkBuffer buffer)
{
    VkBufferMemoryBarrier2 out{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    out.srcStageMask = out.dstStageMask = S(COPY);
    out.srcAccessMask = A(TRANSFER_WRITE);
    out.dstAccessMask = A(TRANSFER_READ);
    out.srcQueueFamilyIndex = out.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    out.buffer = buffer;
    out.size = VK_WHOLE_SIZE;
    return out;
}

VkImageMemoryBarrier2 image_part(VkImage image, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier2 out{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    out.srcStageMask = out.dstStageMask = S(COPY);
    out.srcAccessMask = A(TRANSFER_WRITE);
    out.dstAccessMask = A(TRANSFER_READ);
    out.oldLayout = from;
    out.newLayout = to;
    out.srcQueueFamilyIndex = out.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    out.image = image;
    out.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return out;
}

// Refused arguments: nothing of the command is recorded, earlier commands stay,
// later ones are ignored and the buffer cannot be submitted.
void event2_arguments(Device &device)
{
    Events events(device);
    VkEvent first = events.make(), second = events.make(), destroyed = events.make();
    events.destroy(device.handle, destroyed, nullptr);
    Device other(profile::graphics);
    Events foreign_events(other);
    VkEvent foreign = foreign_events.make();
    Buffer buffer = device.buffer();
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkImage image = device.image(image_memory);

    const Dependency good = scoped(transfer_scope);
    const VkMemoryBarrier2 good_barrier = memory2(transfer_scope);
    unsigned refusals = 0;
    const auto refused = [&](const char *command, const char *what,
            const std::function<void(VkCommandBuffer)> &bad) {
        VkCommandBuffer cb = device.begin();
        set2(cb, first, good);
        bad(cb);
        const uint32_t after_bad = osvgpu_vulkan_fixture_record_count(cb);
        set2(cb, second, good);
        reset2(cb, second);
        wait2(cb, first, good);
        const uint32_t at_end = osvgpu_vulkan_fixture_record_count(cb);
        const VkResult result = device.EndCommandBuffer(cb);
        const unsigned before = fixture::renders;
        check(command, after_bad == 1 && at_end == 1 &&
                result == VK_ERROR_INITIALIZATION_FAILED &&
                device.submit(cb) == VK_ERROR_INITIALIZATION_FAILED &&
                fixture::renders == before && events.reset_state(first),
            std::string("refused whole: ") + what, __LINE__);
        device.release(cb);
        ++refusals;
    };
    const auto set_info = [&](const char *what, const VkDependencyInfo *info) {
        refused(set2_command, what, [&](VkCommandBuffer cb) {
            osvgpu_vulkan_fixture_cmd_set_event2_khr(cb, second, info);
        });
    };
    const auto wait_info = [&](const char *what, const VkDependencyInfo *broken) {
        // The broken info is the second element: the first one must go too.
        refused(wait2_command, what, [&](VkCommandBuffer cb) {
            const VkEvent list[] = {first, second};
            VkDependencyInfo infos[] = {good.info(), good.info()};
            if (broken) infos[1] = *broken;
            osvgpu_vulkan_fixture_cmd_wait_events2_khr(cb, 2, list,
                broken ? infos : nullptr);
        });
    };

    VkBaseInStructure chain{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr};
    VkDependencyInfo info = good.info();
    info.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    set_info("wrong sType", &info);
    wait_info("wrong sType", &info);
    info = good.info();
    info.pNext = &chain;
    set_info("pNext", &info);
    wait_info("pNext", &info);
    set_info("null info", nullptr);
    wait_info("null infos", nullptr);
    for (VkDependencyFlags flags : {VkDependencyFlags{VK_DEPENDENCY_BY_REGION_BIT},
            VkDependencyFlags{VK_DEPENDENCY_DEVICE_GROUP_BIT},
            VkDependencyFlags{VK_DEPENDENCY_VIEW_LOCAL_BIT}, asymmetric_event_flag}) {
        info = good.info();
        info.dependencyFlags = flags;
        set_info("dependency flags", &info);
        wait_info("dependency flags", &info);
    }
    CHECK(barrier2_command, record_only(device, [&](VkCommandBuffer cb) {
        VkDependencyInfo by_region = good.info();
        by_region.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
        osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(cb, &by_region);
    }) == VK_SUCCESS);
    info = good.info();
    info.pMemoryBarriers = nullptr;
    set_info("null memory array", &info);
    wait_info("null memory array", &info);
    info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    info.bufferMemoryBarrierCount = 1;
    set_info("null buffer array", &info);
    wait_info("null buffer array", &info);
    info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    info.imageMemoryBarrierCount = 1;
    set_info("null image array", &info);
    wait_info("null image array", &info);

    Dependency broken = good;
    broken.memory.push_back(good_barrier);
    broken.memory[1].pNext = &chain;
    info = broken.info();
    set_info("barrier pNext", &info);
    wait_info("barrier pNext", &info);
    broken.memory[1] = good_barrier;
    broken.memory[1].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    info = broken.info();
    set_info("barrier sType", &info);
    wait_info("barrier sType", &info);
    // Refused by this profile only: it has no vertex shader.
    broken.memory[1] = memory2({S(VERTEX_SHADER), S(COPY), A(SHADER_READ), 0});
    info = broken.info();
    set_info("profile refusal in the second barrier", &info);
    wait_info("profile refusal in the second dependency", &info);

    // VUID 09391 and 09392, in each kind of barrier.
    for (bool destination : {false, true})
        for (int kind = 0; kind < 3; ++kind) {
            Dependency host = good;
            const auto name_host = [&](auto &barrier) {
                if (destination) {
                    barrier.dstStageMask |= S(HOST);
                    barrier.dstAccessMask = 0;
                } else {
                    barrier.srcStageMask |= S(HOST);
                }
            };
            if (kind == 0) {
                host.memory.push_back(good_barrier);
                name_host(host.memory.back());
            } else if (kind == 1) {
                host.buffers.push_back(buffer_part(buffer.handle));
                name_host(host.buffers.back());
            } else {
                host.images.push_back(image_part(image, VK_IMAGE_LAYOUT_GENERAL,
                    VK_IMAGE_LAYOUT_GENERAL));
                name_host(host.images.back());
            }
            info = host.info();
            set_info("HOST stage", &info);
            // The same dependency is a valid wait outside a render pass.
            CHECK(wait2_command, record_only(device, [&](VkCommandBuffer cb) {
                wait2(cb, first, host);
            }) == VK_SUCCESS);
        }

    for (VkEvent handle : {VkEvent{VK_NULL_HANDLE}, foreign, destroyed}) {
        refused(set2_command, "event", [&](VkCommandBuffer cb) { set2(cb, handle, good); });
        refused(reset2_command, "event", [&](VkCommandBuffer cb) { reset2(cb, handle); });
        refused(wait2_command, "second event", [&](VkCommandBuffer cb) {
            wait2(cb, {first, handle}, {good, good});
        });
    }
    refused(wait2_command, "no events", [&](VkCommandBuffer cb) {
        const VkDependencyInfo one = good.info();
        osvgpu_vulkan_fixture_cmd_wait_events2_khr(cb, 0, &first, &one);
    });
    refused(wait2_command, "null events", [&](VkCommandBuffer cb) {
        const VkDependencyInfo one = good.info();
        osvgpu_vulkan_fixture_cmd_wait_events2_khr(cb, 1, nullptr, &one);
    });
    std::printf("event2-argument-refusals=%u\n", refusals);

    // Not recording: ignored.
    VkCommandBuffer ended = device.begin();
    CHECK(set2_command, device.EndCommandBuffer(ended) == VK_SUCCESS);
    set2(ended, first, good);
    reset2(ended, first);
    wait2(ended, first, good);
    set2(VK_NULL_HANDLE, first, good);
    reset2(VK_NULL_HANDLE, first);
    wait2(VK_NULL_HANDLE, first, good);
    CHECK(set2_command, !osvgpu_vulkan_fixture_record_count(ended) &&
        device.submit(ended) == VK_SUCCESS);
    device.release(ended);

    foreign_events.destroy(other.handle, foreign, nullptr);
    device.DestroyImage(device.handle, image, nullptr);
    device.FreeMemory(device.handle, image_memory, nullptr);
    device.destroy(buffer);
    events.destroy(device.handle, first, nullptr);
    events.destroy(device.handle, second, nullptr);
}

// VUID-vkCmdWaitEvents2-pEvents-10788: a wait for a vkCmdSetEvent2 signal gives
// the same dependency, member for member.
void event2_identity(Device &device)
{
    Events events(device);
    VkEvent event = events.make();
    Buffer buffer = device.buffer(), spare = device.buffer(), copy_to = device.buffer();
    VkDeviceMemory image_memory = VK_NULL_HANDLE, spare_memory = VK_NULL_HANDLE;
    VkImage image = device.image(image_memory),
        spare_image = device.image(spare_memory);
    const auto general = VK_IMAGE_LAYOUT_GENERAL;
    const auto restore = [&] {
        Dependency back;
        back.images = {image_part(image, VK_IMAGE_LAYOUT_UNDEFINED, general),
            image_part(spare_image, VK_IMAGE_LAYOUT_UNDEFINED, general)};
        CHECK(barrier2_command, SUBMIT(barrier2_command, [&](VkCommandBuffer cb) {
            const VkDependencyInfo info = back.info();
            osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(cb, &info);
        }) == VK_SUCCESS);
        CHECK(wait2_command, events.host_reset(device.handle, event) == VK_SUCCESS);
    };

    Dependency base;
    base.memory = {memory2(transfer_scope),
        memory2({S(COPY), S(COPY), A(MEMORY_WRITE), A(MEMORY_READ)})};
    base.buffers = {buffer_part(buffer.handle)};
    base.images = {image_part(image, VK_IMAGE_LAYOUT_UNDEFINED, general)};

    const std::pair<const char *, std::function<void(Dependency &)>> changes[] = {
        // BLIT and COPY lower to the same legacy stage: the comparison is exact.
        {"memory srcStageMask", [](Dependency &d) { d.memory[0].srcStageMask = S(BLIT); }},
        {"memory dstStageMask",
            [](Dependency &d) { d.memory[0].dstStageMask = S(ALL_TRANSFER); }},
        {"memory srcAccessMask",
            [](Dependency &d) { d.memory[0].srcAccessMask = A(MEMORY_WRITE); }},
        {"memory dstAccessMask",
            [](Dependency &d) { d.memory[0].dstAccessMask = A(MEMORY_READ); }},
        {"memory order", [](Dependency &d) { std::swap(d.memory[0], d.memory[1]); }},
        {"one memory barrier more",
            [](Dependency &d) { d.memory.push_back(d.memory[0]); }},
        {"one memory barrier fewer", [](Dependency &d) { d.memory.pop_back(); }},
        {"no buffer barrier", [](Dependency &d) { d.buffers.clear(); }},
        {"no image barrier", [](Dependency &d) { d.images.clear(); }},
        {"buffer srcStageMask", [](Dependency &d) { d.buffers[0].srcStageMask = S(BLIT); }},
        {"buffer dstStageMask", [](Dependency &d) { d.buffers[0].dstStageMask = S(BLIT); }},
        {"buffer srcAccessMask", [](Dependency &d) { d.buffers[0].srcAccessMask = 0; }},
        {"buffer dstAccessMask", [](Dependency &d) { d.buffers[0].dstAccessMask = 0; }},
        {"buffer families", [](Dependency &d) {
            d.buffers[0].srcQueueFamilyIndex = d.buffers[0].dstQueueFamilyIndex = 0; }},
        {"buffer handle", [&](Dependency &d) { d.buffers[0].buffer = spare.handle; }},
        {"buffer offset", [](Dependency &d) { d.buffers[0].offset = 4; }},
        // The same bytes, spelled differently.
        {"buffer size", [](Dependency &d) { d.buffers[0].size = 4096; }},
        {"image srcStageMask", [](Dependency &d) { d.images[0].srcStageMask = S(BLIT); }},
        {"image dstStageMask", [](Dependency &d) { d.images[0].dstStageMask = S(BLIT); }},
        {"image srcAccessMask", [](Dependency &d) { d.images[0].srcAccessMask = 0; }},
        {"image dstAccessMask", [](Dependency &d) { d.images[0].dstAccessMask = 0; }},
        {"image families", [](Dependency &d) {
            d.images[0].srcQueueFamilyIndex = d.images[0].dstQueueFamilyIndex = 0; }},
        {"image handle", [&](Dependency &d) { d.images[0].image = spare_image; }},
        {"image oldLayout",
            [=](Dependency &d) { d.images[0].oldLayout = general; }},
        {"image newLayout", [](Dependency &d) {
            d.images[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; }},
    };
    unsigned mismatches = 0;
    const auto run = [&](const Dependency &signal, const Dependency &wait, bool accepted,
            const std::string &what) {
        restore();
        const unsigned before = fixture::renders;
        const VkResult result = SUBMIT(wait2_command, [&](VkCommandBuffer cb) {
            const VkBufferCopy region{0, 0, 256};
            device.CmdCopyBuffer(cb, buffer.handle, copy_to.handle, 1, &region);
            set2(cb, event, signal);
            wait2(cb, event, wait);
        });
        check(wait2_command, accepted ?
                result == VK_SUCCESS && fixture::renders == before + 1 &&
                    events.set_state(event) :
                result == VK_ERROR_INITIALIZATION_FAILED && fixture::renders == before &&
                    events.reset_state(event),
            what, __LINE__);
    };
    run(base, base, true, "identical, one command buffer");
    for (const auto &change : changes) {
        Dependency changed = base;
        change.second(changed);
        // Each changed dependency is good on its own, so only the difference
        // can refuse the pairs.
        run(changed, changed, true, std::string("valid alone: ") + change.first);
        run(base, changed, false, std::string("wait differs: ") + change.first);
        run(changed, base, false, std::string("signal differs: ") + change.first);
        ++mismatches;
    }
    std::printf("event2-identity-changes=%u\n", mismatches);

    // The comparison itself, also on members that this driver accepts with one
    // value only on a color image.
    Dependency changed = base;
    VkDependencyInfo a = base.info(), b = changed.info();
    CHECK(wait2_command, osvgpu_vulkan_fixture_dependency2_equal(&a, &b));
    for (int member = 0; member < 5; ++member) {
        changed = base;
        VkImageSubresourceRange &range = changed.images[0].subresourceRange;
        uint32_t *members[] = {&range.aspectMask, &range.baseMipLevel, &range.levelCount,
            &range.baseArrayLayer, &range.layerCount};
        ++*members[member];
        b = changed.info();
        check(wait2_command, !osvgpu_vulkan_fixture_dependency2_equal(&a, &b),
            "subresource range member " + std::to_string(member), __LINE__);
    }

    // The record owns copies: the application's arrays may change at once.
    restore();
    VkCommandBuffer cb = device.begin();
    Dependency scratch = base;
    set2(cb, event, scratch);
    std::vector<VkEvent> list{event};
    std::vector<Dependency> waits{scratch};
    wait2(cb, list, waits);
    std::memset(scratch.memory.data(), 0xa5, scratch.memory.size() * sizeof(VkMemoryBarrier2));
    std::memset(waits[0].buffers.data(), 0xa5, sizeof(VkBufferMemoryBarrier2));
    std::memset(waits[0].images.data(), 0xa5, sizeof(VkImageMemoryBarrier2));
    list[0] = VK_NULL_HANDLE;
    CHECK(wait2_command, device.EndCommandBuffer(cb) == VK_SUCCESS &&
        device.submit(cb) == VK_SUCCESS);
    device.release(cb);
    // The event keeps its own reference: the signal outlives the record, and a
    // later submission still compares against it. (UNDEFINED as the old layout
    // is accepted from any layout.)
    CHECK(wait2_command, SUBMIT(wait2_command, [&](VkCommandBuffer later) {
        wait2(later, event, base);
    }) == VK_SUCCESS);
    Dependency other_scope = base;
    other_scope.memory[0].srcStageMask = S(BLIT);
    CHECK(wait2_command, SUBMIT(wait2_command, [&](VkCommandBuffer later) {
        wait2(later, event, other_scope);
    }) == VK_ERROR_INITIALIZATION_FAILED && events.set_state(event));

    device.DestroyImage(device.handle, image, nullptr);
    device.FreeMemory(device.handle, image_memory, nullptr);
    device.DestroyImage(device.handle, spare_image, nullptr);
    device.FreeMemory(device.handle, spare_memory, nullptr);
    device.destroy(buffer);
    device.destroy(spare);
    device.destroy(copy_to);
    events.destroy(device.handle, event, nullptr);
}

enum class signal_by { nothing, host, command1, command2, command2_empty };
enum class wait_by { command1, host_only, none_source, same, mixed, empty };

// Which wait each kind of signal satisfies (VUIDs 03837, 03839, 03841, 03847
// and 10788), within one command buffer and across submissions.
void event2_signal_matrix(Device &device)
{
    Events events(device);
    NEED(events.cmd_set && events.cmd_wait);
    Buffer from = device.buffer(), to = device.buffer();
    static const char *signals[] = {"unsignaled", "vkSetEvent", "vkCmdSetEvent",
        "vkCmdSetEvent2", "vkCmdSetEvent2 empty"};
    static const char *waits[] = {"vkCmdWaitEvents", "wait2 host source",
        "wait2 NONE source", "wait2 transfer source", "wait2 host and transfer source",
        "wait2 empty"};
    static const bool accepted[5][6] = {
        {false, false, false, false, false, false},
        {true, true, true, false, false, true},
        {true, false, false, false, false, false},
        {false, false, false, true, false, false},
        {false, false, false, false, false, true}};
    const Dependency dependency = scoped(transfer_scope);
    unsigned pairs = 0;
    for (int s = 0; s < 5; ++s)
        for (int w = 0; w < 6; ++w)
            for (bool split : {false, true}) {
                const signal_by signal = static_cast<signal_by>(s);
                const wait_by wait = static_cast<wait_by>(w);
                VkEvent event = events.make();
                const auto record_signal = [&](VkCommandBuffer cb) {
                    if (signal == signal_by::command1)
                        events.cmd_set(cb, event, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    if (signal == signal_by::command2) set2(cb, event, dependency);
                    if (signal == signal_by::command2_empty) set2(cb, event, {});
                };
                const auto record_wait = [&](VkCommandBuffer cb) {
                    const VkBufferCopy region{0, 0, 256};
                    device.CmdCopyBuffer(cb, from.handle, to.handle, 1, &region);
                    if (wait == wait_by::command1) events.wait1(cb, event);
                    else if (wait == wait_by::host_only) wait2(cb, event, scoped(host_scope));
                    else if (wait == wait_by::none_source)
                        wait2(cb, event, scoped(none_scope));
                    else if (wait == wait_by::same) wait2(cb, event, dependency);
                    else if (wait == wait_by::mixed) wait2(cb, event, scoped(mixed_scope));
                    else wait2(cb, event, {});
                };
                if (signal == signal_by::host)
                    CHECK(wait2_command,
                        events.host_set(device.handle, event) == VK_SUCCESS);
                if (split)
                    CHECK(wait2_command,
                        SUBMIT(wait2_command, record_signal) == VK_SUCCESS);
                const unsigned before = fixture::renders;
                const VkResult result = SUBMIT(wait2_command, [&](VkCommandBuffer cb) {
                    if (!split) record_signal(cb);
                    record_wait(cb);
                });
                // A refused submission runs nothing: only a signal that was
                // already made stays.
                const bool left_set = signal != signal_by::nothing &&
                    (split || signal == signal_by::host);
                check(wait == wait_by::command1 ? "vkCmdWaitEvents" : wait2_command,
                    accepted[s][w] ?
                        result == VK_SUCCESS && fixture::renders == before + 1 &&
                            events.set_state(event) :
                        result == VK_ERROR_INITIALIZATION_FAILED &&
                            fixture::renders == before &&
                            events.is(event, left_set ? VK_EVENT_SET : VK_EVENT_RESET),
                    std::string(signals[s]) + " then " + waits[w] +
                        (split ? ", two submissions" : ", one command buffer"), __LINE__);
                events.destroy(device.handle, event, nullptr);
                ++pairs;
            }
    std::printf("event2-signal-wait-pairs=%u\n", pairs);
    device.destroy(from);
    device.destroy(to);
}

// A set of a signaled event has no effect: the first signal, and its
// dependency, stay until a reset.
void event2_first_signal_stays(Device &device)
{
    Events events(device);
    const Dependency one = scoped(transfer_scope), two = scoped(blit_scope),
        host = scoped(host_scope);
    using record = std::function<void(VkCommandBuffer, VkEvent)>;
    const record set_one = [&](VkCommandBuffer cb, VkEvent e) { set2(cb, e, one); };
    const record set_two = [&](VkCommandBuffer cb, VkEvent e) { set2(cb, e, two); };
    const record set_old = [&](VkCommandBuffer cb, VkEvent e) {
        events.cmd_set(cb, e, VK_PIPELINE_STAGE_TRANSFER_BIT);
    };
    const record wait_one = [&](VkCommandBuffer cb, VkEvent e) { wait2(cb, e, one); };
    const record wait_two = [&](VkCommandBuffer cb, VkEvent e) { wait2(cb, e, two); };
    const record wait_host = [&](VkCommandBuffer cb, VkEvent e) { wait2(cb, e, host); };
    const record wait_old = [&](VkCommandBuffer cb, VkEvent e) { events.wait1(cb, e); };
    const record host_set;  // empty: vkSetEvent
    const struct {
        const char *name;
        record first, again;
        record good, bad;
    } sequences[] = {
        {"vkSetEvent then set2", host_set, set_one, wait_host, wait_one},
        {"set2 then another set2", set_one, set_two, wait_one, wait_two},
        {"set2 then vkSetEvent", set_one, host_set, wait_one, wait_host},
        {"set2 then vkCmdSetEvent", set_one, set_old, wait_one, wait_old},
        {"vkCmdSetEvent then set2", set_old, set_one, wait_old, wait_one},
    };
    for (const auto &item : sequences)
        for (bool good : {true, false})
            for (bool split : {false, true}) {
                // vkSetEvent is a host command: it cannot sit in a command buffer.
                if (!split && !item.again) continue;
                VkEvent event = events.make();
                const auto apply = [&](const record &step, VkCommandBuffer cb) {
                    if (step) step(cb, event);
                };
                if (!item.first) events.host_set(device.handle, event);
                else CHECK(set2_command, SUBMIT(set2_command, [&](VkCommandBuffer cb) {
                    apply(item.first, cb);
                }) == VK_SUCCESS);
                if (!item.again) events.host_set(device.handle, event);
                else if (split)
                    CHECK(set2_command, SUBMIT(set2_command, [&](VkCommandBuffer cb) {
                        apply(item.again, cb);
                    }) == VK_SUCCESS);
                const VkResult result = SUBMIT(wait2_command, [&](VkCommandBuffer cb) {
                    if (!split) apply(item.again, cb);
                    apply(good ? item.good : item.bad, cb);
                });
                check(set2_command, result ==
                        (good ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED),
                    std::string(item.name) + (good ? ", first signal waited for" :
                        ", second signal not waited for") +
                        (split ? ", split" : ", one buffer"), __LINE__);
                events.destroy(device.handle, event, nullptr);
            }
}

// Waits, resets and new signals in queue order.
void event2_sequencing(Device &device)
{
    Events events(device);
    VkEvent a = events.make(), b = events.make();
    const Dependency one = scoped(transfer_scope), two = scoped(blit_scope);
    const auto clean = [&] {
        events.host_reset(device.handle, a);
        events.host_reset(device.handle, b);
    };
    const auto expect = [&](const char *command, VkResult expected, const char *what,
            const std::function<void(VkCommandBuffer)> &body, int line) {
        const VkResult result = submit_recorded(device, body, command, line);
        check(command, result == expected,
            std::string(what) + ": " + std::to_string(result), line);
    };
#define OK(command, what, ...) expect(command, VK_SUCCESS, what, __VA_ARGS__, __LINE__)
#define NO(command, what, ...) \
    expect(command, VK_ERROR_INITIALIZATION_FAILED, what, __VA_ARGS__, __LINE__)
    OK(wait2_command, "two waits on one signal", [&](VkCommandBuffer cb) {
        set2(cb, a, one); wait2(cb, a, one); wait2(cb, a, one);
    });
    CHECK(wait2_command, events.set_state(a));
    NO(reset2_command, "wait after a reset", [&](VkCommandBuffer cb) {
        wait2(cb, a, one); reset2(cb, a); wait2(cb, a, one);
    });
    // The refused buffer ran nothing, so the signal is still there.
    CHECK(wait2_command, events.set_state(a));
    OK(wait2_command, "signal kept after a refusal", [&](VkCommandBuffer cb) {
        wait2(cb, a, one); reset2(cb, a);
    });
    CHECK(reset2_command, events.reset_state(a));
    NO(reset2_command, "wait after a reset of an earlier submission",
        [&](VkCommandBuffer cb) { wait2(cb, a, one); });
    OK(set2_command, "new signal, new dependency", [&](VkCommandBuffer cb) {
        set2(cb, a, one); wait2(cb, a, one); reset2(cb, a); set2(cb, a, two);
        wait2(cb, a, two);
    });
    NO(set2_command, "the old dependency is gone",
        [&](VkCommandBuffer cb) { wait2(cb, a, one); });
    OK(set2_command, "the new one stays",
        [&](VkCommandBuffer cb) { wait2(cb, a, two); });
    NO(wait2_command, "refused after a planned new signal", [&](VkCommandBuffer cb) {
        reset2(cb, a); set2(cb, a, one); wait2(cb, a, two);
    });
    OK(wait2_command, "a refused plan changes nothing",
        [&](VkCommandBuffer cb) { wait2(cb, a, two); });
    CHECK(reset2_command, events.host_reset(device.handle, a) == VK_SUCCESS);
    NO(reset2_command, "wait after vkResetEvent",
        [&](VkCommandBuffer cb) { wait2(cb, a, two); });
    clean();
    if (events.cmd_reset) {
        OK("vkCmdResetEvent", "vkCmdResetEvent clears a set2 signal",
            [&](VkCommandBuffer cb) {
                set2(cb, a, one);
                events.cmd_reset(cb, a, VK_PIPELINE_STAGE_TRANSFER_BIT);
                events.cmd_set(cb, a, VK_PIPELINE_STAGE_TRANSFER_BIT);
                events.wait1(cb, a);
            });
        clean();
        OK(reset2_command, "vkCmdResetEvent2 clears a vkCmdSetEvent signal",
            [&](VkCommandBuffer cb) {
                events.cmd_set(cb, a, VK_PIPELINE_STAGE_TRANSFER_BIT);
                reset2(cb, a); set2(cb, a, one); wait2(cb, a, one);
            });
        clean();
    }
    NO(wait2_command, "wait before its signal", [&](VkCommandBuffer cb) {
        wait2(cb, a, one); set2(cb, a, one);
    });
    NO(wait2_command, "one of two events unsignaled", [&](VkCommandBuffer cb) {
        set2(cb, a, one); wait2(cb, {a, b}, {one, two});
    });
    OK(wait2_command, "two events, own dependencies", [&](VkCommandBuffer cb) {
        set2(cb, a, one); set2(cb, b, two); wait2(cb, {a, b}, {one, two});
    });
    NO(wait2_command, "dependencies swapped",
        [&](VkCommandBuffer cb) { wait2(cb, {a, b}, {two, one}); });
    OK(wait2_command, "one event twice", [&](VkCommandBuffer cb) {
        wait2(cb, {a, a}, {one, one});
    });
    NO(wait2_command, "one event twice, one wrong",
        [&](VkCommandBuffer cb) { wait2(cb, {a, a}, {one, two}); });
    clean();
    VkCommandBuffer mixed = device.begin();
    set2(mixed, a, one);
    CHECK("vkCmdWaitEvents2", device.EndCommandBuffer(mixed) == VK_SUCCESS);
    VkCommandBuffer core = device.begin();
    wait2(core, a, one, false);
    reset2(core, a, S(COPY), false);
    set2(core, b, two, false);
    CHECK("vkCmdWaitEvents2", device.EndCommandBuffer(core) == VK_SUCCESS);
    const auto batches = [&](VkCommandBuffer x, VkCommandBuffer y) {
        VkSubmitInfo info[2]{};
        info[0].sType = info[1].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        info[0].commandBufferCount = info[1].commandBufferCount = 1;
        info[0].pCommandBuffers = &x;
        info[1].pCommandBuffers = &y;
        return device.QueueSubmit(device.queue, 2, info, VK_NULL_HANDLE);
    };
    CHECK("vkCmdWaitEvents2", batches(core, mixed) == VK_ERROR_INITIALIZATION_FAILED &&
        events.reset_state(a) && events.reset_state(b));
    CHECK("vkCmdWaitEvents2", batches(mixed, core) == VK_SUCCESS);
    CHECK("vkCmdResetEvent2", events.reset_state(a));
    CHECK("vkCmdSetEvent2", events.set_state(b));
    device.release(mixed);
    device.release(core);
#undef OK
#undef NO
    events.destroy(device.handle, a, nullptr);
    events.destroy(device.handle, b, nullptr);
}

// The transitions of a vkCmdSetEvent2 dependency are made by the set, once. A
// vkCmdWaitEvents2 makes transitions only for a host signal. All in queue order.
void event2_layouts(Device &device)
{
    Events events(device);
    VkEvent event = events.make(), other = events.make();
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImage image = device.image(memory);
    const auto general = VK_IMAGE_LAYOUT_GENERAL;
    const auto source = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const auto destination = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    const auto transition = [&](VkImageLayout from, VkImageLayout to) {
        Dependency out;
        out.images = {image_part(image, from, to)};
        return out;
    };
    const auto by_host = [&](VkImageLayout from, VkImageLayout to) {
        Dependency out = transition(from, to);
        out.images[0].srcStageMask = S(HOST);
        out.images[0].srcAccessMask = A(HOST_WRITE);
        return out;
    };
    const auto barrier = [&](VkCommandBuffer cb, const Dependency &dependency) {
        const VkDependencyInfo info = dependency.info();
        osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(cb, &info);
    };
    // True if the tracked layout is "layout". Changes nothing.
    const auto layout_is = [&](VkImageLayout layout) {
        const VkImageLayout other_layout = layout == general ? source : general;
        return SUBMIT(barrier2_command, [&](VkCommandBuffer cb) {
            barrier(cb, transition(layout, other_layout));
            barrier(cb, transition(other_layout, layout));
        }) == VK_SUCCESS;
    };
    const auto start = [&](VkImageLayout layout) {
        events.host_reset(device.handle, event);
        events.host_reset(device.handle, other);
        CHECK(barrier2_command, SUBMIT(barrier2_command, [&](VkCommandBuffer cb) {
            barrier(cb, transition(VK_IMAGE_LAYOUT_UNDEFINED, layout));
        }) == VK_SUCCESS);
    };
    const auto run = [&](const std::function<void(VkCommandBuffer)> &body) {
        return SUBMIT(wait2_command, body);
    };
    const Dependency to_destination = transition(general, destination);

    // The set alone makes the transition.
    start(general);
    CHECK(set2_command, run([&](VkCommandBuffer cb) {
        set2(cb, event, to_destination);
    }) == VK_SUCCESS);
    CHECK(set2_command, layout_is(destination) && !layout_is(general));
    // A wait of a later submission does not make it again, nor does a second.
    CHECK(wait2_command, run([&](VkCommandBuffer cb) {
        wait2(cb, event, to_destination);
        wait2(cb, event, to_destination);
    }) == VK_SUCCESS);
    CHECK(wait2_command, layout_is(destination));
    // In one command buffer: made at the set, so a barrier between the set and
    // the waits starts from the new layout, and no wait undoes what it did.
    start(general);
    CHECK(wait2_command, run([&](VkCommandBuffer cb) {
        set2(cb, event, to_destination);
        barrier(cb, transition(destination, source));
        wait2(cb, event, to_destination);
        wait2(cb, event, to_destination);
    }) == VK_SUCCESS);
    CHECK(wait2_command, layout_is(source));
    // The old layout of a set must be the tracked one, waited for or not.
    start(source);
    CHECK(set2_command, run([&](VkCommandBuffer cb) {
        set2(cb, event, to_destination);
    }) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(set2_command, layout_is(source) && events.reset_state(event));
    // A set of a signaled event makes no transition, whoever signaled it.
    start(general);
    CHECK(set2_command, run([&](VkCommandBuffer cb) {
        set2(cb, event, to_destination);
        set2(cb, event, transition(general, source));
    }) == VK_SUCCESS);
    CHECK(set2_command, layout_is(destination));
    start(general);
    events.host_set(device.handle, event);
    CHECK(set2_command, run([&](VkCommandBuffer cb) {
        set2(cb, event, to_destination);
    }) == VK_SUCCESS);
    CHECK(set2_command, layout_is(general));
    // For a host signal the wait makes the transition, each time it is recorded.
    CHECK(wait2_command, run([&](VkCommandBuffer cb) {
        wait2(cb, event, by_host(general, destination));
    }) == VK_SUCCESS);
    CHECK(wait2_command, layout_is(destination));
    CHECK(wait2_command, run([&](VkCommandBuffer cb) {
        wait2(cb, event, by_host(general, source));
    }) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(wait2_command, run([&](VkCommandBuffer cb) {
        wait2(cb, event, by_host(destination, source));
        wait2(cb, event, by_host(destination, source));
    }) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(wait2_command, layout_is(destination));
    // One wait for a host signal and a set: only the host element transitions.
    start(general);
    VkDeviceMemory second_memory = VK_NULL_HANDLE;
    VkImage second = device.image(second_memory);
    Dependency second_to_source;
    second_to_source.images = {image_part(second, VK_IMAGE_LAYOUT_UNDEFINED, source)};
    events.host_set(device.handle, other);
    CHECK(wait2_command, run([&](VkCommandBuffer cb) {
        set2(cb, event, second_to_source);
        wait2(cb, {event, other}, {second_to_source, by_host(general, destination)});
    }) == VK_SUCCESS);
    CHECK(wait2_command, layout_is(destination));
    CHECK(wait2_command, run([&](VkCommandBuffer cb) {
        barrier(cb, [&] {
            Dependency probe;
            probe.images = {image_part(second, source, general)};
            return probe;
        }());
    }) == VK_SUCCESS);
    // Equal layouts change nothing.
    start(destination);
    CHECK(wait2_command, run([&](VkCommandBuffer cb) {
        set2(cb, event, transition(general, general));
        wait2(cb, event, transition(general, general));
    }) == VK_SUCCESS);
    CHECK(wait2_command, layout_is(destination));
    device.DestroyImage(device.handle, image, nullptr);
    device.FreeMemory(device.handle, memory, nullptr);
    device.DestroyImage(device.handle, second, nullptr);
    device.FreeMemory(device.handle, second_memory, nullptr);
    events.destroy(device.handle, event, nullptr);
    events.destroy(device.handle, other, nullptr);
}

// Every split of set, wait and reset over a primary and secondaries.
void event2_secondaries(Device &device)
{
    Events events(device);
    VkEvent event = events.make();
    const Dependency one = scoped(transfer_scope), two = scoped(blit_scope);
    for (unsigned in_secondary = 0; in_secondary < 8; ++in_secondary)
        for (bool matching : {true, false}) {
            events.host_reset(device.handle, event);
            const std::function<void(VkCommandBuffer)> steps[] = {
                [&](VkCommandBuffer cb) { set2(cb, event, one); },
                [&](VkCommandBuffer cb) { wait2(cb, event, matching ? one : two); },
                [&](VkCommandBuffer cb) { reset2(cb, event); }};
            std::vector<VkCommandBuffer> secondaries;
            VkCommandBuffer primary = device.begin();
            for (unsigned i = 0; i < 3; ++i) {
                if (!(in_secondary & (1u << i))) {
                    steps[i](primary);
                    continue;
                }
                VkCommandBuffer inner = device.begin(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
                steps[i](inner);
                CHECK(wait2_command, device.EndCommandBuffer(inner) == VK_SUCCESS);
                device.CmdExecuteCommands(primary, 1, &inner);
                secondaries.push_back(inner);
            }
            CHECK(wait2_command, device.EndCommandBuffer(primary) == VK_SUCCESS);
            const VkResult result = device.submit(primary);
            check(wait2_command, result == (matching ? VK_SUCCESS :
                    VK_ERROR_INITIALIZATION_FAILED) && events.reset_state(event),
                "secondary split " + std::to_string(in_secondary) +
                    (matching ? " matching" : " mismatched"), __LINE__);
            device.release(primary);
            for (VkCommandBuffer inner : secondaries) device.release(inner);
        }
    // Resetting a secondary invalidates the primary that executes it.
    VkCommandBuffer inner = device.begin(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    set2(inner, event, one);
    CHECK(set2_command, device.EndCommandBuffer(inner) == VK_SUCCESS);
    VkCommandBuffer primary = device.begin();
    device.CmdExecuteCommands(primary, 1, &inner);
    CHECK(set2_command, device.EndCommandBuffer(primary) == VK_SUCCESS);
    device.release(inner);
    CHECK(set2_command, device.submit(primary) == VK_ERROR_INITIALIZATION_FAILED &&
        events.reset_state(event));
    device.release(primary);
    events.destroy(device.handle, event, nullptr);
}

// copy A to B, set, wait, copy B to C, reset, copy C to D. Each event change is
// made after the packet before it has finished and before the next one is sent.
void event2_ordered_execution(Device &device)
{
    Events events(device);
    VkEvent event = events.make();
    Buffer a = device.buffer(), b = device.buffer(), c = device.buffer(),
        d = device.buffer();
    const VkBufferCopy region{0, 0, 4096};
    const Dependency between = scoped(transfer_scope);
    const unsigned early_at_start = fixture::early_renders;
    unsigned seed = 5, variants = 0;
    for (bool use_secondary : {false, true})
        for (bool use_submit2 : {false, true})
            for (bool khr : {true, false}) {
                seed += 11;
                std::memset(a.data, static_cast<int>(seed), 4096);
                for (Buffer *item : {&b, &c, &d}) std::memset(item->data, 0, 4096);
                events.host_reset(device.handle, event);
                VkCommandBuffer secondaries[2] = {
                    device.begin(VK_COMMAND_BUFFER_LEVEL_SECONDARY),
                    device.begin(VK_COMMAND_BUFFER_LEVEL_SECONDARY)};
                set2(secondaries[0], event, between, khr);
                wait2(secondaries[0], event, between, khr);
                reset2(secondaries[1], event, S(COPY), khr);
                for (VkCommandBuffer item : secondaries)
                    CHECK(set2_command, device.EndCommandBuffer(item) == VK_SUCCESS);
                VkCommandBuffer cb = device.begin();
                device.CmdCopyBuffer(cb, a.handle, b.handle, 1, &region);
                if (use_secondary) device.CmdExecuteCommands(cb, 1, &secondaries[0]);
                else {
                    set2(cb, event, between, khr);
                    wait2(cb, event, between, khr);
                }
                device.CmdCopyBuffer(cb, b.handle, c.handle, 1, &region);
                if (use_secondary) device.CmdExecuteCommands(cb, 1, &secondaries[1]);
                else reset2(cb, event, S(COPY), khr);
                device.CmdCopyBuffer(cb, c.handle, d.handle, 1, &region);
                record_memory2(cb, {memory2(to_host_scope)});
                CHECK(set2_command, device.EndCommandBuffer(cb) == VK_SUCCESS);
                const unsigned first = fixture::renders;
                unsigned observed = 0;
                std::atomic<bool> done{false};
                std::atomic<int> completed_at_signal{-1};
                fixture::observer = [&] {
                    const unsigned packet = fixture::renders - first;
                    ++observed;
                    if (packet == 1) CHECK(set2_command, events.reset_state(event));
                    if (packet == 2) {
                        CHECK(wait2_command, events.set_state(event) &&
                            !std::memcmp(a.data, b.data, 4096));
                        // The signal stays until the reset behind this packet,
                        // so the poller cannot miss it.
                        for (unsigned i = 0; i < 1000 && completed_at_signal < 0; ++i)
                            Sleep(2);
                    }
                    if (packet == 3)
                        CHECK(reset2_command, events.reset_state(event) &&
                            !std::memcmp(a.data, c.data, 4096));
                };
                // A host that polls: when it first sees the signal, the copy
                // before the set has finished.
                std::function<void()> poll = [&] {
                    while (!done) {
                        if (events.status(device.handle, event) == VK_EVENT_SET) {
                            completed_at_signal =
                                static_cast<int>(fixture::completed - first);
                            return;
                        }
                        Sleep(0);
                    }
                };
                HANDLE poller = CreateThread(nullptr, 0, [](void *context) -> DWORD {
                    (*static_cast<std::function<void()> *>(context))();
                    return 0;
                }, &poll, 0, nullptr);
                NEED(poller);
                const VkResult result = use_submit2 ? device.submit2(cb) : device.submit(cb);
                done = true;
                WaitForSingleObject(poller, INFINITE);
                CloseHandle(poller);
                fixture::observer = nullptr;
                CHECK(wait2_command, result == VK_SUCCESS && observed == 3 &&
                    fixture::completed == first + 3 && !std::memcmp(a.data, d.data, 4096) &&
                    events.reset_state(event));
                CHECK(set2_command, completed_at_signal >= 1);
                device.release(cb);
                for (VkCommandBuffer item : secondaries) device.release(item);
                ++variants;
            }
    CHECK(wait2_command, fixture::early_renders == early_at_start);
    std::printf("event2-ordered-variants=%u early-renders=%u\n", variants,
        static_cast<unsigned>(fixture::early_renders - early_at_start));

    // A first packet that never finishes: nothing after it runs.
    std::memset(c.data, 0, 4096);
    events.host_reset(device.handle, event);
    VkCommandBuffer cb = device.begin();
    device.CmdCopyBuffer(cb, a.handle, b.handle, 1, &region);
    set2(cb, event, between);
    wait2(cb, event, between);
    device.CmdCopyBuffer(cb, b.handle, c.handle, 1, &region);
    CHECK(wait2_command, device.EndCommandBuffer(cb) == VK_SUCCESS);
    const unsigned first = fixture::renders;
    fixture::stall = true;
    CHECK(wait2_command, device.submit(cb) == VK_ERROR_DEVICE_LOST &&
        fixture::renders == first + 1 && !c.data[0]);
    CHECK(wait2_command, events.is(event, VK_ERROR_DEVICE_LOST));
    CHECK(wait2_command, device.submit(cb) == VK_ERROR_DEVICE_LOST &&
        fixture::renders == first + 1);
    fixture::stall = false;
    ++fixture::completed; // the stalled packet is abandoned with the device
    device.release(cb);
    events.destroy(device.handle, event, nullptr);
    for (Buffer *item : {&a, &b, &c, &d}) device.destroy(*item);
}

// Allocation failure at every point of each command, the lifetime of the shared
// dependency, and submission failures.
void event2_allocation_failures()
{
    failing_allocator state;
    const VkAllocationCallbacks callbacks{&state, failing_allocator::allocate,
        failing_allocator::reallocate, failing_allocator::release, nullptr, nullptr};
    {
        Device device(profile::graphics, &callbacks,
            VK_KHR_MAINTENANCE_1_EXTENSION_NAME, &callbacks);
        Events events(device);
        VkEvent a = events.make(), b = events.make();
        Buffer buffer = device.buffer();
        VkDeviceMemory image_memory = VK_NULL_HANDLE;
        VkImage image = device.image(image_memory);
        Dependency large = scoped(transfer_scope);
        large.memory.push_back(large.memory[0]);
        large.buffers = {buffer_part(buffer.handle)};
        large.images = {image_part(image, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_GENERAL)};
        const Dependency small = scoped(blit_scope);
        const struct {
            const char *command;
            std::function<void(VkCommandBuffer)> body;
            uint32_t records;
            unsigned minimum;
        } targets[] = {
            // The dependency copy and the record.
            {set2_command, [&](VkCommandBuffer cb) { set2(cb, a, large); }, 1, 2},
            {reset2_command, [&](VkCommandBuffer cb) { reset2(cb, a); }, 1, 1},
            // The record, both lists, two copies and five barrier nodes.
            {wait2_command, [&](VkCommandBuffer cb) { wait2(cb, {a, b}, {large, small}); },
                6, 10},
        };
        for (const auto &target : targets) {
            unsigned failures = 0;
            for (int allowed = 0; allowed < 64; ++allowed) {
                VkCommandBuffer cb = device.begin();
                const int empty = state.live;
                reset2(cb, b);
                const int before = state.live;
                state.remaining = allowed;
                target.body(cb);
                const bool injected = !state.remaining;
                state.remaining = -1;
                const uint32_t records = osvgpu_vulkan_fixture_record_count(cb);
                const int after = state.live;
                const VkResult result = device.EndCommandBuffer(cb);
                if (result == VK_SUCCESS) {
                    check(target.command, records == 1 + target.records,
                        "every record present", __LINE__);
                } else {
                    check(target.command, injected && records == 1 && after == before &&
                            result == VK_ERROR_OUT_OF_HOST_MEMORY,
                        "failure point " + std::to_string(allowed) +
                            " leaves only the earlier command", __LINE__);
                }
                NEED(device.ResetCommandPool(device.handle, device.pool, 0) == VK_SUCCESS);
                check(target.command, state.live == empty,
                    "reset frees all, point " + std::to_string(allowed), __LINE__);
                device.release(cb);
                if (result == VK_SUCCESS) break;
                ++failures;
            }
            check(target.command, failures >= target.minimum,
                "failure points " + std::to_string(failures), __LINE__);
            std::printf("command=%s allocation-failure-points=%u\n", target.command,
                failures);
        }

        // The signal holds one allocation after its record is gone, until the
        // event gives the dependency up.
        const int baseline = state.live;
        const auto signal_and_drop = [&] {
            CHECK(set2_command, SUBMIT(set2_command, [&](VkCommandBuffer cb) {
                set2(cb, a, small);
            }) == VK_SUCCESS);
            CHECK(set2_command, state.live == baseline + 1);
        };
        signal_and_drop();
        CHECK(wait2_command, SUBMIT(wait2_command, [&](VkCommandBuffer cb) {
            wait2(cb, a, small);
        }) == VK_SUCCESS && state.live == baseline + 1);
        CHECK(set2_command, events.host_reset(device.handle, a) == VK_SUCCESS &&
            state.live == baseline);
        signal_and_drop();
        CHECK(reset2_command, SUBMIT(reset2_command, [&](VkCommandBuffer cb) {
            reset2(cb, a);
        }) == VK_SUCCESS && state.live == baseline);
        signal_and_drop();
        events.destroy(device.handle, a, nullptr);
        CHECK(set2_command, state.live == baseline - 1); // the dependency and the event
        a = events.make();

        // It also outlives the secondary and the pool that recorded it.
        {
            VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            VkCommandPool main_pool = device.pool;
            failing_allocator pool_state;
            const VkAllocationCallbacks pool_callbacks{&pool_state,
                failing_allocator::allocate, failing_allocator::reallocate,
                failing_allocator::release, nullptr, nullptr};
            VkCommandPool pool = VK_NULL_HANDLE;
            NEED(device.CreateCommandPool(device.handle, &pool_info, &pool_callbacks,
                &pool) == VK_SUCCESS);
            device.pool = pool;
            VkCommandBuffer inner = device.begin(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
            set2(inner, a, small);
            CHECK(set2_command, device.EndCommandBuffer(inner) == VK_SUCCESS);
            VkCommandBuffer primary = device.begin();
            device.CmdExecuteCommands(primary, 1, &inner);
            CHECK(set2_command, device.EndCommandBuffer(primary) == VK_SUCCESS &&
                device.submit(primary) == VK_SUCCESS);
            device.DestroyCommandPool(device.handle, pool, &pool_callbacks);
            device.pool = main_pool;
            CHECK(set2_command, !pool_state.live);
            CHECK(wait2_command, SUBMIT(wait2_command, [&](VkCommandBuffer cb) {
                wait2(cb, a, small);
            }) == VK_SUCCESS);
            CHECK(wait2_command, SUBMIT(wait2_command, [&](VkCommandBuffer cb) {
                reset2(cb, a);
            }) == VK_SUCCESS);
        }

        // A submission that cannot be allocated changes no event or layout.
        CHECK(barrier2_command, events.host_reset(device.handle, a) == VK_SUCCESS);
        VkCommandBuffer cb = device.begin();
        set2(cb, a, large);
        wait2(cb, a, large);
        CHECK(wait2_command, device.EndCommandBuffer(cb) == VK_SUCCESS);
        const unsigned renders = fixture::renders;
        for (auto inject : {osvgpu_vulkan_fixture_fail_command_allocation_after,
                osvgpu_vulkan_fixture_fail_layout_allocation_after}) {
            inject(0);
            const VkResult result = device.submit(cb);
            inject(-1);
            CHECK(wait2_command, result == VK_ERROR_OUT_OF_HOST_MEMORY &&
                events.reset_state(a) && fixture::renders == renders);
        }
        CHECK(wait2_command, device.submit(cb) == VK_SUCCESS && events.set_state(a));
        device.release(cb);

        // A destroyed device frees what events that were left behind hold.
        // (Leaving them is invalid usage; the driver frees them.)
        device.DestroyImage(device.handle, image, nullptr);
        device.FreeMemory(device.handle, image_memory, nullptr);
        device.destroy(buffer);
    }
    check(set2_command, !state.live,
        "live allocations after the device: " + std::to_string(state.live), __LINE__);
    std::printf("event2-live-allocations-after=%d\n", state.live);
}

// Inside a render pass a wait takes no barriers, as vkCmdWaitEvents here, and a
// set or reset is refused.
void event2_render_pass(Device &device)
{
    Events events(device);
    VkEvent event = events.make();
    const auto gdpa =
        cast<PFN_vkGetDeviceProcAddr>(gipa(device.instance, "vkGetDeviceProcAddr"));
#define LOAD(name) const auto name = cast<PFN_vk##name>(gdpa(device.handle, "vk" #name)); \
    NEED(name);
    LOAD(CreateImageView) LOAD(DestroyImageView) LOAD(CreateRenderPass)
    LOAD(DestroyRenderPass) LOAD(CreateFramebuffer) LOAD(DestroyFramebuffer)
    LOAD(CmdBeginRenderPass) LOAD(CmdEndRenderPass)
#undef LOAD
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.extent = {64, 64, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image = VK_NULL_HANDLE;
    NEED(device.CreateImage(device.handle, &image_info, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    device.GetImageMemoryRequirements(device.handle, image, &requirements);
    VkDeviceMemory memory = device.memory_for(requirements);
    NEED(device.BindImageMemory(device.handle, image, memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = image_info.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    NEED(CreateImageView(device.handle, &view_info, nullptr, &view) == VK_SUCCESS);
    VkAttachmentDescription attachment{};
    attachment.format = image_info.format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    const VkSubpassDependency leave{0, VK_SUBPASS_EXTERNAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &leave;
    VkRenderPass pass = VK_NULL_HANDLE;
    NEED(CreateRenderPass(device.handle, &pass_info, nullptr, &pass) == VK_SUCCESS);
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.pAttachments = &view;
    framebuffer_info.width = framebuffer_info.height = 64;
    framebuffer_info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    NEED(CreateFramebuffer(device.handle, &framebuffer_info, nullptr, &framebuffer) ==
        VK_SUCCESS);
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass;
    begin.framebuffer = framebuffer;
    begin.renderArea = {{0, 0}, {64, 64}};
    VkClearValue clear{};
    begin.clearValueCount = 1;
    begin.pClearValues = &clear;
    const auto inside = [&](const std::function<void(VkCommandBuffer)> &body) {
        return record_only(device, [&](VkCommandBuffer cb) {
            CmdBeginRenderPass(cb, &begin, VK_SUBPASS_CONTENTS_INLINE);
            body(cb);
            CmdEndRenderPass(cb);
        });
    };
    CHECK("setup", inside([](VkCommandBuffer) {}) == VK_SUCCESS);
    CHECK(wait2_command, inside([&](VkCommandBuffer cb) {
        wait2(cb, event, {});
    }) == VK_SUCCESS);
    for (const Scope &scope : {transfer_scope, host_scope})
        CHECK(wait2_command, inside([&](VkCommandBuffer cb) {
            wait2(cb, event, scoped(scope));
        }) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(wait2_command, inside([&](VkCommandBuffer cb) {
        wait2(cb, {event, event}, {Dependency{}, scoped(transfer_scope)});
    }) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(set2_command, inside([&](VkCommandBuffer cb) {
        set2(cb, event, {});
    }) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(reset2_command, inside([&](VkCommandBuffer cb) {
        reset2(cb, event);
    }) == VK_ERROR_INITIALIZATION_FAILED);
    DestroyFramebuffer(device.handle, framebuffer, nullptr);
    DestroyRenderPass(device.handle, pass, nullptr);
    DestroyImageView(device.handle, view, nullptr);
    device.DestroyImage(device.handle, image, nullptr);
    device.FreeMemory(device.handle, memory, nullptr);
    events.destroy(device.handle, event, nullptr);
}

// A queue gate: work submitted behind submit_blocked() stays queued until open().
struct Timeline {
    Device &device;
    PFN_vkDestroySemaphore destroy;
    PFN_vkSignalSemaphoreKHR signal;
    VkSemaphore semaphore = VK_NULL_HANDLE;

    explicit Timeline(Device &d) : device(d)
    {
        const auto gdpa =
            cast<PFN_vkGetDeviceProcAddr>(gipa(d.instance, "vkGetDeviceProcAddr"));
        const auto create =
            cast<PFN_vkCreateSemaphore>(gdpa(d.handle, "vkCreateSemaphore"));
        destroy = cast<PFN_vkDestroySemaphore>(gdpa(d.handle, "vkDestroySemaphore"));
        signal = cast<PFN_vkSignalSemaphoreKHR>(gdpa(d.handle, "vkSignalSemaphoreKHR"));
        NEED(create && destroy && signal);
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        info.pNext = &type;
        NEED(create(d.handle, &info, nullptr, &semaphore) == VK_SUCCESS);
    }
    ~Timeline() { destroy(device.handle, semaphore, nullptr); }
    VkResult submit_blocked(VkCommandBuffer cb)
    {
        const uint64_t gate = 1;
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkTimelineSemaphoreSubmitInfo values{
            VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        values.waitSemaphoreValueCount = 1;
        values.pWaitSemaphoreValues = &gate;
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.pNext = &values;
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &semaphore;
        info.pWaitDstStageMask = &stage;
        info.commandBufferCount = 1;
        info.pCommandBuffers = &cb;
        return device.QueueSubmit(device.queue, 1, &info, VK_NULL_HANDLE);
    }
    void open()
    {
        VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        info.semaphore = semaphore;
        info.value = 1;
        signal(device.handle, &info);
    }
};

// A queued submission holds the events and the resources a vkCmdSetEvent2 names,
// with no wait that would hold them too. Only deferred (timeline) submissions
// pin anything in this driver; a synchronous one returns after its last command.
void event2_deferred_lifetime()
{
    failing_allocator state;
    const VkAllocationCallbacks callbacks{&state, failing_allocator::allocate,
        failing_allocator::reallocate, failing_allocator::release, nullptr, nullptr};
    {
        Device device(profile::graphics, nullptr, VK_KHR_MAINTENANCE_1_EXTENSION_NAME,
            &callbacks, true);
        Events events(device);
        Timeline timeline(device);
        Buffer held = device.buffer();
        VkDeviceMemory image_memory = VK_NULL_HANDLE;
        VkImage image = device.image(image_memory);
        VkEvent event = events.make();
        Dependency holds = scoped(transfer_scope);
        holds.buffers = {buffer_part(held.handle)};
        holds.images = {image_part(image, VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_GENERAL)};
        const auto live = [&](VkBuffer b, VkImage i, VkEvent e) {
            return osvgpu_vulkan_fixture_resource_live(device.handle, b, i, e);
        };
        VkCommandBuffer cb = device.begin();
        set2(cb, event, holds);
        CHECK(set2_command, device.EndCommandBuffer(cb) == VK_SUCCESS);
        CHECK(set2_command, timeline.submit_blocked(cb) == VK_SUCCESS);
        device.DestroyBuffer(device.handle, held.handle, nullptr);
        device.DestroyImage(device.handle, image, nullptr);
        events.destroy(device.handle, event, nullptr);
        CHECK(set2_command, live(held.handle, VK_NULL_HANDLE, VK_NULL_HANDLE));
        CHECK(set2_command, live(VK_NULL_HANDLE, image, VK_NULL_HANDLE));
        CHECK(set2_command, live(VK_NULL_HANDLE, VK_NULL_HANDLE, event));
        timeline.open();
        CHECK(set2_command, device.QueueSubmit(device.queue, 0, nullptr,
            VK_NULL_HANDLE) == VK_SUCCESS);
        // All three are retired now, and the event with its dependency.
        CHECK(set2_command, !live(held.handle, VK_NULL_HANDLE, VK_NULL_HANDLE));
        CHECK(set2_command, !live(VK_NULL_HANDLE, image, VK_NULL_HANDLE));
        CHECK(set2_command, !live(VK_NULL_HANDLE, VK_NULL_HANDLE, event));
        device.release(cb);
        device.FreeMemory(device.handle, image_memory, nullptr);
        device.FreeMemory(device.handle, held.memory, nullptr);
    }
    check(set2_command, !state.live,
        "live allocations after deferred retirement: " + std::to_string(state.live),
        __LINE__);
}

// A timeline submission is validated when it is queued, before the work ahead of
// it has run. Use the queued signal to validate its wait dependency.
void event2_timeline_recheck(bool signal_changes_ahead)
{
    Device device(profile::graphics, nullptr, VK_KHR_MAINTENANCE_1_EXTENSION_NAME,
        nullptr, true);
    Events events(device);
    Timeline timeline(device);
    Buffer from = device.buffer(), to = device.buffer();
    std::memset(from.data, 0x5a, 4096);
    VkEvent event = events.make(), later = events.make();
    const Dependency one = scoped(transfer_scope), two = scoped(blit_scope);
    CHECK(set2_command, SUBMIT(set2_command, [&](VkCommandBuffer cb) {
        set2(cb, event, one);
    }) == VK_SUCCESS);

    VkCommandBuffer ahead = device.begin();
    if (signal_changes_ahead) {
        reset2(ahead, event);
        set2(ahead, event, two);
    } else {
        set2(ahead, later, one);
    }
    CHECK(set2_command, device.EndCommandBuffer(ahead) == VK_SUCCESS);
    CHECK(wait2_command, timeline.submit_blocked(ahead) == VK_SUCCESS);

    VkCommandBuffer later_wait = VK_NULL_HANDLE;
    if (!signal_changes_ahead) {
        // Keep the queued wait alive until the predecessor releases it.
        later_wait = device.begin();
        wait2(later_wait, later, one);
        CHECK(wait2_command, device.EndCommandBuffer(later_wait) == VK_SUCCESS);
        CHECK(wait2_command, device.submit(later_wait) == VK_SUCCESS);
    }
    VkCommandBuffer behind = device.begin();
    const VkBufferCopy region{0, 0, 256};
    wait2(behind, event, one);
    device.CmdCopyBuffer(behind, from.handle, to.handle, 1, &region);
    CHECK(wait2_command, device.EndCommandBuffer(behind) == VK_SUCCESS);
    const unsigned renders = fixture::renders;
    // The replacement dependency is already known at submit time.
    const VkResult submitted = device.submit(behind);
    CHECK(wait2_command, submitted == (signal_changes_ahead ?
        VK_ERROR_INITIALIZATION_FAILED : VK_SUCCESS) && fixture::renders == renders);
    timeline.open();
    const VkResult idle = device.QueueSubmit(device.queue, 0, nullptr, VK_NULL_HANDLE);
    if (signal_changes_ahead) {
        check(wait2_command, fixture::renders == renders && !to.data[0] &&
                idle == VK_SUCCESS,
            "an incompatible wait is refused without losing the device", __LINE__);
    } else {
        check(wait2_command, events.set_state(later) && fixture::renders == renders + 1 && to.data[0] == 0x5a &&
                idle == VK_SUCCESS,
            "an unchanged signal lets the queued wait pass", __LINE__);
    }
    if (later_wait) device.release(later_wait);
    device.release(ahead);
    device.release(behind);
    events.destroy(device.handle, event, nullptr);
    events.destroy(device.handle, later, nullptr);
    device.destroy(from);
    device.destroy(to);
}

void event2_tests()
{
    for (profile kind : {profile::transfer, profile::graphics, profile::draw,
            profile::conditional, profile::depth, profile::compute}) {
        Device device(kind);
        event2_not_exposed(device);
        event2_profile_gate(device);
        if (kind == profile::transfer || kind == profile::compute) continue;
        event2_scopes(device);
        event2_reset_stages(device);
    }
    {
        // Linear transfer images need maintenance1.
        Device device(profile::graphics, nullptr, VK_KHR_MAINTENANCE_1_EXTENSION_NAME);
        event2_arguments(device);
        event2_identity(device);
        event2_signal_matrix(device);
        event2_first_signal_stays(device);
        event2_sequencing(device);
        event2_layouts(device);
        event2_secondaries(device);
    }
    {
        // A 64x64 color attachment needs the extended graphics features.
        Device device(profile::depth);
        event2_render_pass(device);
    }
    event2_allocation_failures();
    {
        // The stalled packet loses the device.
        Device device(profile::graphics);
        event2_ordered_execution(device);
    }
    event2_deferred_lifetime();
    event2_timeline_recheck(false);
    event2_timeline_recheck(true);
}
