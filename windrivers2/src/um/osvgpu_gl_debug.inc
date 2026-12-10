bool debug_source(GLenum source)
{
    return source >= GL_DEBUG_SOURCE_API && source <= GL_DEBUG_SOURCE_OTHER;
}

bool debug_type(GLenum type)
{
    return (type >= GL_DEBUG_TYPE_ERROR && type <= GL_DEBUG_TYPE_OTHER) ||
        type == GL_DEBUG_TYPE_MARKER || type == GL_DEBUG_TYPE_PUSH_GROUP || type == GL_DEBUG_TYPE_POP_GROUP;
}

bool debug_severity(GLenum severity)
{
    return (severity >= GL_DEBUG_SEVERITY_HIGH && severity <= GL_DEBUG_SEVERITY_LOW) ||
        severity == GL_DEBUG_SEVERITY_NOTIFICATION;
}

bool debug_message_enabled(const CoreDebugState &debug, GLenum source, GLenum type, GLuint id, GLenum severity)
{
    for (auto group = debug.groups.rbegin(); group != debug.groups.rend(); ++group) {
        for (auto rule = group->filters.rbegin(); rule != group->filters.rend(); ++rule) {
            if ((rule->source == GL_DONT_CARE || rule->source == source) &&
                (rule->type == GL_DONT_CARE || rule->type == type) &&
                (rule->severity == GL_DONT_CARE || rule->severity == severity) &&
                (rule->ids.empty() || std::binary_search(rule->ids.begin(), rule->ids.end(), id)))
                return rule->enabled;
        }
    }
    return severity != GL_DEBUG_SEVERITY_LOW;
}

void queue_core_debug(Context &context, GLenum source, GLenum type, GLuint id, GLenum severity,
                      const char *text, size_t length)
{
    auto &debug = context.debug;
    if (!debug.output || !debug_message_enabled(debug, source, type, id, severity)) return;
    auto &target = debug.callback ? debug.pending : debug.log;
    if (target.size() >= core_debug_log_limit) return;
    target.push_back({source, type, id, severity,
                      std::string(text, std::min(length, size_t(core_debug_message_length - 1)))});
}

// Drivers may queue messages under drawable or texture locks. Run application
// callbacks only after the outer dispatch guard has returned from that work.
void deliver_core_debug()
{
    thread_local bool delivering = false;
    if (!current || !current->core || delivering || in_surface_setup ||
        current->debug.pending.empty()) return;
    const auto entry = binding_serial;
    auto &debug = current->debug;
    delivering = true;
    while (entry == binding_serial && !debug.pending.empty()) {
        auto message = std::move(debug.pending.front());
        debug.pending.pop_front();
        if (debug.output && debug.callback)
            debug.callback(message.source, message.type, message.id, message.severity,
                           static_cast<GLsizei>(message.text.size()), message.text.c_str(), debug.user);
    }
    delivering = false;
}

void APIENTRY coreDebugMessageCallback(GLDEBUGPROC callback, const void *user)
{
    current->debug.callback = callback;
    current->debug.user = user;
}

void APIENTRY coreDebugMessageControl(GLenum source, GLenum type, GLenum severity, GLsizei count,
                                       const GLuint *ids, GLboolean enabled)
{
    if ((source != GL_DONT_CARE && !debug_source(source)) ||
        (type != GL_DONT_CARE && !debug_type(type)) ||
        (severity != GL_DONT_CARE && !debug_severity(severity))) { set_error(GL_INVALID_ENUM); return; }
    if (count < 0 || (count && !ids)) { set_error(GL_INVALID_VALUE); return; }
    if (count && (source == GL_DONT_CARE || type == GL_DONT_CARE || severity != GL_DONT_CARE)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    CoreDebugFilter rule{source, type, severity, enabled != GL_FALSE, {}};
    if (count) {
        rule.ids.assign(ids, ids + count);
        std::sort(rule.ids.begin(), rule.ids.end());
        rule.ids.erase(std::unique(rule.ids.begin(), rule.ids.end()), rule.ids.end());
    }
    auto &filters = current->debug.groups.back().filters;
    if (source == GL_DONT_CARE && type == GL_DONT_CARE && severity == GL_DONT_CARE) filters.clear();
    filters.erase(std::remove_if(filters.begin(), filters.end(), [&](const auto &existing) {
        return existing.source == source && existing.type == type && existing.severity == severity &&
               existing.ids == rule.ids;
    }), filters.end());
    filters.push_back(std::move(rule));
}

bool core_debug_length(const char *text, GLsizei length, GLsizei limit, size_t &size)
{
    size = text ? (length < 0 ? strnlen(text, limit) : static_cast<size_t>(length)) : 0;
    if (size >= static_cast<size_t>(limit)) { set_error(GL_INVALID_VALUE); return false; }
    return true;
}

void APIENTRY coreDebugMessageInsert(GLenum source, GLenum type, GLuint id, GLenum severity,
                                     GLsizei length, const GLchar *message)
{
    if (!current->debug.output) return;
    if ((source != GL_DEBUG_SOURCE_APPLICATION && source != GL_DEBUG_SOURCE_THIRD_PARTY) ||
        !debug_type(type) || !debug_severity(severity)) { set_error(GL_INVALID_ENUM); return; }
    size_t size = 0;
    if (core_debug_length(message, length, core_debug_message_length, size))
        queue_core_debug(*current, source, type, id, severity, message ? message : "", size);
}

GLuint APIENTRY coreGetDebugMessageLog(GLuint count, GLsizei capacity, GLenum *sources, GLenum *types,
                                      GLuint *ids, GLenum *severities, GLsizei *lengths, GLchar *text)
{
    if (text && capacity < 0) { set_error(GL_INVALID_VALUE); return 0; }
    auto &log = current->debug.log;
    GLuint copied = 0;
    while (copied < count && !log.empty()) {
        const auto &message = log.front();
        const auto length = static_cast<GLsizei>(message.text.size() + 1);
        if (text && length > capacity) break;
        if (sources) sources[copied] = message.source;
        if (types) types[copied] = message.type;
        if (ids) ids[copied] = message.id;
        if (severities) severities[copied] = message.severity;
        if (lengths) lengths[copied] = length;
        if (text) {
            memcpy(text, message.text.c_str(), length);
            text += length;
            capacity -= length;
        }
        log.pop_front();
        ++copied;
    }
    return copied;
}

void APIENTRY corePushDebugGroup(GLenum source, GLuint id, GLsizei length, const GLchar *message)
{
    if (source != GL_DEBUG_SOURCE_APPLICATION && source != GL_DEBUG_SOURCE_THIRD_PARTY) {
        set_error(GL_INVALID_ENUM); return;
    }
    auto &groups = current->debug.groups;
    if (groups.size() >= core_debug_group_limit) { set_error(GL_STACK_OVERFLOW); return; }
    size_t size = 0;
    if (!core_debug_length(message, length, core_debug_message_length, size)) return;
    groups.push_back({source, id, std::string(message ? message : "", size), {}});
    queue_core_debug(*current, source, GL_DEBUG_TYPE_PUSH_GROUP, id, GL_DEBUG_SEVERITY_NOTIFICATION,
                     groups.back().text.data(), size);
}

void APIENTRY corePopDebugGroup()
{
    auto &groups = current->debug.groups;
    if (groups.size() <= 1) { set_error(GL_STACK_UNDERFLOW); return; }
    const auto group = std::move(groups.back());
    groups.pop_back();
    queue_core_debug(*current, group.source, GL_DEBUG_TYPE_POP_GROUP, group.id, GL_DEBUG_SEVERITY_NOTIFICATION,
                     group.text.data(), group.text.size());
}

bool debug_object_exists(GLenum type, GLuint id)
{
    const auto &state = current->programmable;
    switch (type) {
    case GL_BUFFER: {
        const auto it = state.buffers.find(id);
        if (it != state.buffers.end() && it->second) return true;
        break;
    }
    case GL_SHADER: if (state.shaders.count(id)) return true; break;
    case GL_PROGRAM: if (state.programs.count(id)) return true; break;
    case GL_VERTEX_ARRAY: if (coreIsVertexArray(id)) return true; break;
    case GL_QUERY: if (state.queries.count(id) && state.queries.at(id).target) return true; break;
    case GL_PROGRAM_PIPELINE: break;
    case GL_TRANSFORM_FEEDBACK: if (coreIsTransformFeedback(id)) return true; break;
    case GL_SAMPLER: if (state.samplers.count(id)) return true; break;
    case GL_RENDERBUFFER: if (state.renderbuffers.count(id)) return true; break;
    case GL_FRAMEBUFFER: if (state.framebuffers.count(id)) return true; break;
    default: set_error(GL_INVALID_ENUM); return false;
    }
    set_error(GL_INVALID_VALUE);
    return false;
}

void APIENTRY coreObjectLabel(GLenum type, GLuint id, GLsizei length, const GLchar *text)
{
    size_t size = 0;
    if (type == GL_TEXTURE) {
        ListLock<true> lock(current->list_space->texture_lock);
        auto *texture = id ? *find_texture(id) : nullptr;
        if (!texture || !texture->defined) { set_error(GL_INVALID_VALUE); return; }
        if (core_debug_length(text, length, core_debug_label_length, size))
            texture->debug_label.assign(text ? text : "", size);
        return;
    }
    if (!debug_object_exists(type, id) || !core_debug_length(text, length, core_debug_label_length, size))
        return;
    auto &labels = current->debug.labels;
    if (size) labels[{type, id}].assign(text, size);
    else labels.erase({type, id});
}

void APIENTRY coreGetObjectLabel(GLenum type, GLuint id, GLsizei capacity, GLsizei *length, GLchar *text)
{
    if (type == GL_TEXTURE) {
        ListLock<false> lock(current->list_space->texture_lock);
        const auto *texture = id ? *find_texture(id) : nullptr;
        if (!texture || !texture->defined) { set_error(GL_INVALID_VALUE); return; }
        copy_core_log(texture->debug_label.c_str(), capacity, length, text);
        return;
    }
    if (!debug_object_exists(type, id)) return;
    const auto &labels = current->debug.labels;
    const auto it = labels.find({type, id});
    copy_core_log(it == labels.end() ? "" : it->second.c_str(), capacity, length, text);
}

void APIENTRY coreObjectPtrLabel(const void *ptr, GLsizei length, const GLchar *text)
{
    const auto fence = find_core_fence(ptr);
    if (!fence) { set_error(GL_INVALID_VALUE); return; }
    size_t size = 0;
    if (!core_debug_length(text, length, core_debug_label_length, size)) return;
    ListLock<true> lock(current->list_space->fence_lock);
    fence->label.assign(text ? text : "", size);
}

void APIENTRY coreGetObjectPtrLabel(const void *ptr, GLsizei capacity, GLsizei *length, GLchar *text)
{
    const auto fence = find_core_fence(ptr);
    if (!fence) { set_error(GL_INVALID_VALUE); return; }
    ListLock<false> lock(current->list_space->fence_lock);
    copy_core_log(fence->label.c_str(), capacity, length, text);
}
