#pragma once

// ============================================================================
//  写盘前的 dirty 判定 —— 单一定义处。
// ============================================================================
//
//  问题（实测）：`Config::save()` 有 7 处调用点，全部是"用户动作后立刻写盘"，
//  **没有一处先判断这次动作是否真的改变了要写入的字段**。
//  实测连续 5 次 save() 且状态不变 -> 5 次打开文件、内容却只有 1 种
//  （`S1_nochange_writes=4`，即 4/5 是白写）。
//
//  最密集的空写来源是"关闭菜单"（Hooks.cpp）：开/关菜单**本身不改变任何
//  配置字段**（只翻转 gui->is_open），却每次关闭都触发一次完整写盘 ——
//  反复按 Insert 就反复重写同一字节序列，只留下 mtime 变化。
//
//  本文件只做一件事：判断"这一次写盘会不会产生和磁盘上已有的完全相同的字节"。
//  会 -> 跳过；不会 -> 照常写。
//
//  ---------------------------------------------------------------------------
//  为什么要"比对快照 + 比对磁盘"两层，而不是只比对快照
//  ---------------------------------------------------------------------------
//  只靠进程内快照（上次写成功的那份 payload）有一个失效场景：文件在进程
//  运行期间被外部改动或删除（用户手改配置、清理工具、另一个实例）。此时
//  快照仍等于 payload，会**跳过写盘**，于是磁盘上留下一份不是我们写的、
//  也可能是被删空的文件。
//
//  所以判定分两步：
//    1. 快照比对（O(1)，最常见路径）—— 不相等就直接写，不做 IO；
//    2. 快照相等时，再把磁盘文件读回来逐字节比对。
//       相等  -> 这次写盘是**可证明的 no-op**，跳过是安全的；
//       不等  -> 磁盘被外部改过/被删，照常写（自愈）。
//
//  第 2 步只在"本来就要跳过"时才发生，成本是一次 ~377 字节的读，换掉一次
//  写 + 一次 MoveFileExW。磁盘**内容**完全等价：跳过的前提就是目标文件已经
//  是这份字节。
//
//  ---------------------------------------------------------------------------
//  开关
//  ---------------------------------------------------------------------------
//  R3NZSKIN_CONFIG_WRITE_THROTTLE
//    · 未设置 / 无法识别的值 -> 开启（与原子写同一套 "默认开" 语义）
//    · 0 / false / n / no     -> 关闭，回到"每次调用都写"
//  运行时回滚不需要重建 DLL。
//
//  ---------------------------------------------------------------------------
//  本项**不做**的事
//  ---------------------------------------------------------------------------
//    · 不改 JSON 字段、不改配置路径、不改加载兼容
//    · 不改按英雄持久化语义（docs/47）：hero key 的写入条件与时机一字未动
//    · 不改 7 处调用点、不改调用顺序、不改"什么动作触发 save()"
//    · 不改写入字节（跳过与否，最终磁盘内容相同）
//    · 不碰原子写机制（只在"决定要写"之后沿用它的路径）
//
//  也就是说：本项**只改"该不该写"**，不改"怎么写"、不改"什么时候被调用"。
// ============================================================================

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "config_paths.hpp"

namespace r3nz_write_throttle {

	// 开关是否开启。与 atomic_write_enabled() 共用同一套
	// "默认开、置 0/false/n/no 关、其余保守按开" 的取值语义。
	[[nodiscard]] inline bool enabled() noexcept
	{
		return r3nz_config_path::env_flag_default_on(r3nz_config_path::kEnvWriteThrottle);
	}

	// 目标文件此刻的字节是否**恰好**等于 payload。
	// 任何读失败（文件不存在、无权限、被独占）一律返回 false ——
	// 语义是"无法证明跳过是安全的，那就照常写"，宁可多写一次也不丢改动。
	[[nodiscard]] inline bool file_matches(const std::filesystem::path& target,
	                                       const std::string& payload) noexcept
	{
		auto in{ std::ifstream(target, std::ios::binary) };
		if (!in.good())
			return false;
		std::string disk{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		return disk == payload;
	}

	// 唯一的判定入口：要不要跳过这次写盘。
	//   throttleEnabled  —— 开关状态
	//   snapshotEqual    —— payload 是否等于本进程上次**成功落盘**的字节
	//   diskEqual        —— 仅在 snapshotEqual 为真时才有意义：磁盘是否也是这份字节
	//
	// 短路顺序是刻意的：快照不等时不必做磁盘 IO。
	[[nodiscard]] inline bool should_skip(bool throttleEnabled,
	                                     bool snapshotEqual,
	                                     bool diskEqual) noexcept
	{
		if (!throttleEnabled)
			return false;
		if (!snapshotEqual)
			return false;
		return diskEqual;
	}

} // namespace r3nz_write_throttle
