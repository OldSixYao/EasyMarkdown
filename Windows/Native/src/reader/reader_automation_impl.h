#pragma once

#include "reader/reader_automation.h"

#include <ole2.h>
#include <UIAutomation.h>
#include <wrl/implements.h>

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace easymarkdown::reader::automation {

class Invocation {
public:
    template <typename Operation>
    Invocation(const Operation& operation) noexcept
        : context_(std::addressof(operation)), run_([](const void* context) -> HRESULT {
            return (*static_cast<const Operation*>(context))();
        }) {}

    [[nodiscard]] HRESULT operator()() const { return run_(context_); }

private:
    const void* context_;
    HRESULT (*run_)(const void*);
};

struct OffsetRange {
    std::size_t start{}, end{};
    bool operator==(const OffsetRange&) const = default;
};

struct DisclosureRange {
    std::uint32_t id;
    document::TextRange summary;
};

class TextIndex {
public:
    explicit TextIndex(const document::MarkdownDocument& model);
    [[nodiscard]] std::size_t size() const noexcept { return length_; }
    [[nodiscard]] std::size_t offset(document::TextPosition point) const noexcept;
    [[nodiscard]] OffsetRange offsets(document::TextRange range) const noexcept;
    [[nodiscard]] document::TextPosition position(std::size_t offset) const noexcept;
    [[nodiscard]] document::TextRange positions(OffsetRange range) const noexcept;
    [[nodiscard]] std::wstring copy(OffsetRange range) const;
    [[nodiscard]] std::optional<LONG> style(OffsetRange range) const noexcept;
    [[nodiscard]] std::optional<OffsetRange> find_style(OffsetRange range, LONG style, bool backward) const noexcept;
    [[nodiscard]] OffsetRange enclosing(std::size_t offset, TextUnit unit);
    [[nodiscard]] std::size_t advance(std::size_t offset, TextUnit unit, int count, int& moved);

private:
    // Store only the extra UTF-16 units needed to match clipboard line endings.
    struct LineUnit {
        std::size_t source{}, normalized{};
        wchar_t value{};
    };

    struct Block {
        std::size_t start{}, length{};
        std::vector<LineUnit> added_characters;
    };

    [[nodiscard]] std::size_t block_at(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t next_block(std::size_t block) const noexcept;
    [[nodiscard]] LONG block_style(std::size_t block) const noexcept;
    [[nodiscard]] const std::vector<std::size_t>& boundaries(std::size_t block, TextUnit unit);
    void append_block_slice(std::wstring& text, std::size_t block, OffsetRange local) const;

    const document::MarkdownDocument& model_;
    std::vector<Block> blocks_;
    std::size_t length_{};
    std::size_t boundary_block_{static_cast<std::size_t>(-1)};
    TextUnit boundary_unit_{TextUnit_Document};
    std::vector<std::size_t> boundary_cache_;
};

class State {
public:
    State(HWND window, ReaderAutomationCallbacks callbacks);
    [[nodiscard]] HWND window() const noexcept { return window_.load(); }
    [[nodiscard]] ReaderAutomationCallbacks& callbacks() noexcept { return callbacks_; }
    [[nodiscard]] TextIndex& text();
    [[nodiscard]] const std::vector<DisclosureRange>& disclosures();
    [[nodiscard]] const DisclosureRange* disclosure(std::uint32_t id);
    [[nodiscard]] HRESULT invoke(Invocation operation) noexcept;
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_.load(); }
    void remember_range(ITextRangeProvider* range, OffsetRange& offsets, std::uint64_t revision);
    void forget_range(ITextRangeProvider* range) noexcept;
    [[nodiscard]] std::optional<OffsetRange> lookup_range(ITextRangeProvider* range) noexcept;
    void dispatch_pending() noexcept;
    void reset_text() noexcept { index_.reset(); disclosures_.reset(); ++revision_; }
    void disconnect() noexcept;

private:
    struct Request;

    [[nodiscard]] HRESULT apply(Invocation operation) noexcept;

    std::atomic<HWND> window_;
    std::atomic<std::uint64_t> revision_{};
    DWORD thread_;
    ReaderAutomationCallbacks callbacks_;
    std::optional<TextIndex> index_;
    std::optional<std::vector<DisclosureRange>> disclosures_;
    std::mutex mutex_;
    std::vector<std::shared_ptr<Request>> pending_;
    // The provider APIs pass their own peer range interface back for comparisons.
    struct RangeEntry { OffsetRange* offsets; std::uint64_t revision; };
    std::unordered_map<ITextRangeProvider*, RangeEntry> ranges_;
};

[[nodiscard]] HRESULT make_text_range(std::shared_ptr<State> state, IRawElementProviderSimple* owner,
    OffsetRange range, ITextRangeProvider** result) noexcept;
[[nodiscard]] Microsoft::WRL::ComPtr<IRawElementProviderSimple> make_disclosure_provider(
    const std::shared_ptr<State>& state, IRawElementProviderSimple* owner, std::uint32_t id) noexcept;
[[nodiscard]] std::optional<std::uint32_t> disclosure_provider_id(IRawElementProviderSimple* provider, HWND window) noexcept;

[[nodiscard]] constexpr HRESULT unavailable() noexcept {
    return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
}

} // namespace easymarkdown::reader::automation
