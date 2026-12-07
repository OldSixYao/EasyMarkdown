#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace easymarkdown::app {

using DocumentTabId = std::uintptr_t;

struct DocumentFileId {
    std::uint64_t volume{};
    std::array<unsigned char, 16> file{};
    bool operator==(const DocumentFileId&) const = default;
};

struct DocumentIdentity {
    std::filesystem::path path;
    std::optional<DocumentFileId> file_id;
};

struct DocumentTab {
    DocumentTabId id{};
    DocumentIdentity identity;
    bool modified{};
};

[[nodiscard]] DocumentIdentity identify_document(const std::filesystem::path& path);

class DocumentTabs {
public:
    explicit DocumentTabs(bool enabled = true) noexcept : enabled_(enabled) {}

    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] bool set_enabled(bool enabled);
    [[nodiscard]] bool insert(DocumentTab tab, DocumentTabId origin = 0);
    [[nodiscard]] bool update(DocumentTab tab);
    void remove(DocumentTabId id) noexcept;
    [[nodiscard]] bool select(DocumentTabId id) noexcept;
    [[nodiscard]] bool detach(DocumentTabId id);
    [[nodiscard]] bool reorder(DocumentTabId id, std::size_t destination) noexcept;

    [[nodiscard]] const DocumentTab* entry(DocumentTabId id) const noexcept;
    [[nodiscard]] DocumentTabId find(const DocumentIdentity& identity) const noexcept;
    [[nodiscard]] DocumentTabId active() const noexcept { return active_; }
    [[nodiscard]] DocumentTabId selected(DocumentTabId id) const noexcept;
    [[nodiscard]] DocumentTabId adjacent(DocumentTabId id, bool backwards) const noexcept;
    [[nodiscard]] std::span<const DocumentTabId> group(DocumentTabId id) const noexcept;
    [[nodiscard]] std::vector<DocumentTabId> visible() const;
    [[nodiscard]] std::wstring label(DocumentTabId id) const;

private:
    struct Group {
        std::vector<DocumentTabId> order;
        DocumentTabId selected{};
    };

    [[nodiscard]] std::size_t group_index(DocumentTabId id) const noexcept;

    std::vector<DocumentTab> entries_;
    std::vector<Group> groups_;
    DocumentTabId active_{};
    bool enabled_{};
};

inline constexpr UINT document_tabs_changed = WM_APP + 52;
inline constexpr int document_tab_band_id = 220;
inline constexpr int document_tab_control_id = 221;
inline constexpr int new_document_tab_button_id = 222;

class DocumentTabCoordinator {
public:
    DocumentTabCoordinator(HINSTANCE instance, UINT open_command, UINT close_command, bool enabled = true);
    ~DocumentTabCoordinator();
    DocumentTabCoordinator(const DocumentTabCoordinator&) = delete;
    DocumentTabCoordinator& operator=(const DocumentTabCoordinator&) = delete;

    [[nodiscard]] HWND find_document(const std::filesystem::path& path) const;
    [[nodiscard]] bool attach_window(HWND window, const std::filesystem::path& path, bool modified, HWND origin = nullptr);
    void update_window(HWND window, const std::filesystem::path& path, bool modified);
    void remove_window(HWND window) noexcept;
    void note_activation(HWND window) noexcept;
    void activate(HWND window);
    void advance(HWND window, bool backwards);
    void detach(HWND window);
    void set_enabled(bool enabled);
    [[nodiscard]] bool enabled() const noexcept;
    [[nodiscard]] bool has_multiple_tabs(HWND window) const noexcept;
    [[nodiscard]] HWND tab_control(HWND window) const noexcept;
    void refresh_theme(HWND window) noexcept;
    [[nodiscard]] int layout(HWND window, RECT client, int top, UINT dpi) noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace easymarkdown::app
