#pragma once

#include <mutex>

#include "imgui/imgui.h"

class R3nzSkinLogger {
public:
    R3nzSkinLogger() { this->clear(); }

    void clear() noexcept
    {
        // 【2026-12-05】与 addLog/draw 共享 buffer，必须加锁。
        // 原先 clear 也改 ImVector，而 GUI 的"清空"按钮在渲染线程、
        // addLog 在工作线程 —— 两者并发会破坏 ImVector 内部指针。
        const std::lock_guard<std::recursive_mutex> lock{ this->mtx };
        this->buffer.clear();
        this->lineOffsets.clear();
        this->lineOffsets.push_back(0);
    }

    // 【2026-12-05 修真正数据竞争】原实现无锁 append。
    //
    // 调用方有两条线程：
    //   · DllAttach 工作线程：cheatManager.start 之后一路 addLog
    //   · Present 渲染线程：GUI 的日志标签页每帧 draw()
    // ImGuiTextBuffer::appendfv 与 ImVector<int>::push_back 都会
    // 重新分配/搬移内部指针，两个线程同时进来会直接把堆写坏，
    // 表现为随机崩溃或日志内容错乱 —— 而崩溃点在渲染回调里，
    // 用户只会看到"游戏突然闪退"。
    void addLog(const char* fmt, ...) noexcept
    {
        const std::lock_guard<std::recursive_mutex> lock{ this->mtx };

        auto old_size{ this->buffer.size() };
        va_list args;
        va_start(args, fmt);
        buffer.appendfv(fmt, args);
        va_end(args);
        for (const auto new_size{ this->buffer.size() }; old_size < new_size; ++old_size) {
            if (this->buffer[old_size] == '\n')
                this->lineOffsets.push_back(old_size + 1);
        }
    }

    void draw() noexcept
    {
        // 绘制期间持有锁：buffer 的 begin() 指针在 draw 全程被使用，
        // 若工作线程中途 addLog 触发重分配，这里会读到已释放的内存。
        const std::lock_guard<std::recursive_mutex> lock{ this->mtx };

        if (ImGui::BeginPopup("Options")) {
            ImGui::Checkbox("自动滚动", &this->autoScroll);
            ImGui::EndPopup();
        }

        if (ImGui::Button("选项"))
            ImGui::OpenPopup("Options");

        ImGui::SameLine();
        if (ImGui::Button("清空"))
            this->clear();

        ImGui::SameLine();
        if (ImGui::Button("复制"))
            ImGui::LogToClipboard();

        ImGui::SameLine();
        filter.Draw("筛选", -100.0f);

        ImGui::Separator();
        ImGui::BeginChild("scrolling", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        
        const auto buf{ this->buffer.begin() };
        const auto bufEnd{ this->buffer.end() };
        
        if (this->filter.IsActive()) {
            for (auto line_no{ 0 }; line_no < this->lineOffsets.Size; ++line_no) {
                const auto line_start{ buf + this->lineOffsets[line_no] };
                const auto line_end{ (line_no + 1 < this->lineOffsets.Size) ? (buf + this->lineOffsets[line_no + 1] - 1) : bufEnd };
                if (this->filter.PassFilter(line_start, line_end))
                    ImGui::TextUnformatted(line_start, line_end);
            }
        } else {
            ImGuiListClipper clipper;
            clipper.Begin(this->lineOffsets.Size);
            while (clipper.Step()) {
                for (auto line_no{ clipper.DisplayStart }; line_no < clipper.DisplayEnd; ++line_no) {
                    const auto line_start{ buf + this->lineOffsets[line_no] };
                    const auto line_end{ (line_no + 1 < this->lineOffsets.Size) ? (buf + this->lineOffsets[line_no + 1] - 1) : bufEnd };
                    ImGui::TextUnformatted(line_start, line_end);
                }
            }
            clipper.End();
        }
        
        ImGui::PopStyleVar();

        if (this->autoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
            ImGui::SetScrollHereY(1.0f);

        ImGui::EndChild();
    }
private:
    ImGuiTextBuffer buffer;
    ImGuiTextFilter filter;
    ImVector<int> lineOffsets;
    bool autoScroll{ true };

    // 保护 buffer / lineOffsets。工作线程写、渲染线程读，必须串行化。
    mutable std::recursive_mutex mtx;
};
