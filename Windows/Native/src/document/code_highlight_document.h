#pragma once

#include <ILexer.h>
#include <Scintilla.h>

#include <algorithm>
#include <string>
#include <vector>

namespace easymarkdown::document {

class HighlightDocument final : public Scintilla::IDocument {
public:
    explicit HighlightDocument(const std::string& text) : text_(text), styles_(text.size(), '\0') {
        for (std::size_t pos = 0; pos < text_.size(); ++pos) {
            if (text_[pos] == '\r' && pos + 1 < text_.size() && text_[pos + 1] == '\n') {
                ++pos;
            }
            if (text_[pos] == '\r' || text_[pos] == '\n') {
                line_starts_.push_back(static_cast<Sci_Position>(pos + 1));
            }
        }
        line_levels_.resize(line_starts_.size(), SC_FOLDLEVELBASE);
        line_states_.resize(line_starts_.size());
    }

    [[nodiscard]] bool ok() const noexcept { return error_ == 0; }

    static bool continuation_byte(unsigned char byte) noexcept { return (byte & 0xc0) == 0x80; }

    static Sci_Position character_width(unsigned char byte) noexcept {
        if (byte < 0xc0 || byte >= 0xf5) return 1;
        if (byte < 0xe0) return 2;
        if (byte < 0xf0) return 3;
        return 4;
    }

    int SCI_METHOD Version() const override { return Scintilla::dvRelease4; }
    void SCI_METHOD SetErrorStatus(int status) override { error_ = status; }
    Sci_Position SCI_METHOD Length() const override { return static_cast<Sci_Position>(text_.size()); }

    void SCI_METHOD GetCharRange(char* buffer, Sci_Position position, Sci_Position length) const override {
        const auto offset = static_cast<std::size_t>(std::clamp(position, Sci_Position{0}, Length()));
        if (length <= 0) return;
        const auto count = static_cast<std::size_t>(length);
        const auto copied = text_.copy(buffer, count, offset);
        std::fill(buffer + copied, buffer + count, '\0');
    }

    char SCI_METHOD StyleAt(Sci_Position position) const override {
        return position >= 0 && position < Length() ? styles_[static_cast<std::size_t>(position)] : 0;
    }

    Sci_Position SCI_METHOD LineFromPosition(Sci_Position position) const override {
        const auto offset = std::clamp(position, Sci_Position{0}, Length());
        return std::ranges::upper_bound(line_starts_, offset) - line_starts_.begin() - 1;
    }

    Sci_Position SCI_METHOD LineStart(Sci_Position line) const override {
        if (line < 0) return 0;
        const auto index = static_cast<std::size_t>(line);
        return index < line_starts_.size() ? line_starts_[index] : Length();
    }

    int SCI_METHOD GetLevel(Sci_Position line) const override { return get_line(line_levels_, line, SC_FOLDLEVELBASE); }
    int SCI_METHOD SetLevel(Sci_Position line, int level) override { return set_line(line_levels_, line, level, SC_FOLDLEVELBASE); }
    int SCI_METHOD GetLineState(Sci_Position line) const override { return get_line(line_states_, line, 0); }
    int SCI_METHOD SetLineState(Sci_Position line, int state) override { return set_line(line_states_, line, state, 0); }
    void SCI_METHOD StartStyling(Sci_Position position) override {
        styled_ = std::clamp(position, Sci_Position{0}, Length());
    }

    bool SCI_METHOD SetStyleFor(Sci_Position length, char style) override {
        if (!valid_run(length)) return false;
        std::fill_n(styles_.begin() + styled_, length, style);
        styled_ += length;
        return true;
    }

    bool SCI_METHOD SetStyles(Sci_Position length, const char* styles) override {
        if (!valid_run(length)) return false;
        std::copy_n(styles, length, styles_.begin() + styled_);
        styled_ += length;
        return true;
    }

    void SCI_METHOD DecorationSetCurrentIndicator(int) override {}
    void SCI_METHOD DecorationFillRange(Sci_Position, int, Sci_Position) override {}
    void SCI_METHOD ChangeLexerState(Sci_Position, Sci_Position) override {}
    int SCI_METHOD CodePage() const override { return SC_CP_UTF8; }
    bool SCI_METHOD IsDBCSLeadByte(char) const override { return false; }
    const char* SCI_METHOD BufferPointer() override { return text_.c_str(); }

    int SCI_METHOD GetLineIndentation(Sci_Position line) override {
        const auto end = LineEnd(line);
        int indent = 0;
        for (auto position = LineStart(line); position < end; ++position) {
            const char byte = text_[static_cast<std::size_t>(position)];
            if (byte == ' ') {
                ++indent;
            } else if (byte == '\t') {
                indent += 4 - indent % 4;
            } else {
                break;
            }
        }
        return indent;
    }

    Sci_Position SCI_METHOD LineEnd(Sci_Position line) const override {
        auto end = LineStart(line + 1);
        const auto start = LineStart(line);
        if (end > start && text_[static_cast<std::size_t>(end - 1)] == '\n') --end;
        if (end > start && text_[static_cast<std::size_t>(end - 1)] == '\r') --end;
        return end;
    }

    Sci_Position SCI_METHOD GetRelativePosition(Sci_Position start, Sci_Position offset) const override {
        auto position = std::clamp(start, Sci_Position{0}, Length());
        while (offset > 0) {
            if (position == Length()) return -1;
            position += character_width(static_cast<unsigned char>(text_[static_cast<std::size_t>(position)]));
            --offset;
        }
        while (offset < 0) {
            if (position == 0) return -1;
            do {
                --position;
            } while (position > 0 && continuation_byte(static_cast<unsigned char>(text_[static_cast<std::size_t>(position)])));
            ++offset;
        }
        return position;
    }

    int SCI_METHOD GetCharacterAndWidth(Sci_Position position, Sci_Position* width_out) const override {
        if (position < 0 || position >= Length()) {
            if (width_out) *width_out = 1;
            return 0;
        }
        const auto index = static_cast<std::size_t>(position);
        const auto lead = static_cast<unsigned char>(text_[index]);
        const auto width = character_width(lead);
        if (width_out) *width_out = width;
        if (width == 1) return lead;
        int scalar = lead & (0x7f >> width);
        for (Sci_Position i = 1; i < width; ++i) {
            scalar = scalar * 64 + (static_cast<unsigned char>(text_[index + static_cast<std::size_t>(i)]) & 0x3f);
        }
        return scalar;
    }

private:
    static int get_line(const std::vector<int>& values, Sci_Position line, int fallback) {
        const auto index = static_cast<std::size_t>(line);
        return index < values.size() ? values[index] : fallback;
    }

    static int set_line(std::vector<int>& values, Sci_Position line, int value, int fallback) {
        const auto index = static_cast<std::size_t>(line);
        if (index >= values.size()) return fallback;
        const int previous = values[index];
        values[index] = value;
        return previous;
    }

    [[nodiscard]] bool valid_run(Sci_Position length) const noexcept { return length >= 0 && length <= Length() - styled_; }

    const std::string& text_;
    std::string styles_;
    std::vector<Sci_Position> line_starts_{0};
    std::vector<int> line_states_;
    std::vector<int> line_levels_;
    Sci_Position styled_{};
    int error_{};
};

} // namespace easymarkdown::document
