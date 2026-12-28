#pragma once

// ============================================================================
//  R13（降低封号概率研究）：导出名的单一定义处。
// ============================================================================
//
//  背景：hid.dll 的导出表里有 44 个系统 hid/hidp 函数 + HidProxyResolve
//  + R3nzSkinStartWorker = 46 个。前 45 个是"像真 hid.dll"所必需的，
//  最后一个不是 —— 它是本项目的内部入口，名字里带完整品牌。
//
//  导出表是**最容易读的静态指纹**：任何进程 `GetProcAddress(m, "R3nzSkinStartWorker")`
//  或直接 dump 导出名（`dumpbin /exports`、`pefile`、`objdump -p`）都能一眼看到，
//  不需要枚举模块、不需要读内存、不受 ACE 模块枚举拦截影响。与 R3（版本资源）、
//  R4（命名对象）、R6（窗口类名）、R5（磁盘路径）同属"品牌字符串命中"这一类。
//
//  R13 只做一件事：把这个导出名换成**中性**名字，其余 45 个导出、导出总数、
//  序数、调用约定、函数体一律不动。
//
//  设计约束：
//   1. 单一定义处：新名只在 `kWorkerExportName` 出现。**但这个字符串必须以
//      字面量形式同时出现在以下 4 处**（C++ 导出声明、导入声明、两个外部校验工具），
//      所以用本头文件统一，避免改一半造成"导出改了、校验还在找旧名"的静默失效
//      （那会让发布校验永远报 missing export，或让 keepalive 认不出自家产物）。
//   2. 命名空间语义不变：仍用 `extern "C"` + `__cdecl` + `__declspec(dllexport)`，
//      序数不变（导出表按名字排序，改名会改变**顺序位置**但**不改变总数与可见性**）。
//   3. 不做字符串加密/混淆：新名以明文常量留在二进制里。R13 的收益只在
//      "品牌字符串条数"，不在"不可见"。
//   4. 旧名以注释形式保留在本文件中（供迁移与排查），但**不出现在二进制里** ——
//      这是与 R5 旧配置路径不同的取舍：旧路径必须留着才能读老配置，
//      而旧导出名没有任何调用方需要兼容（hid_proxy 与 DLL 同批构建）。
//
//  回滚：
//    · 代码级：`git restore R3nzSkin/export_names.hpp R3nzSkin/R3nzSkin.cpp \
//              tools/proxy/hid_proxy.cpp tools/proxy/loadtest_full.cpp \
//              tools/keepalive/keepalive.cpp tools/release/oneclick_release.bat`
//              然后重跑 `tools/proxy/build_proxy_full.bat` 与 `tools/keepalive/build_keepalive.bat`。
//    · 注意新旧**不能混用**：keepalive 的 `IsOurBuild()` 用该名判定"是不是自家产物"，
//      DLL 与 exe 必须同批构建。
// ============================================================================

namespace r3nz_export {

	// 工作线程入口的导出名（R13 起中性化）。
	// 旧名：R3nzSkinStartWorker（品牌完整，是导出表里唯一的品牌命中）
	inline constexpr char kWorkerExportName[] = "HidExtStartWorker";

} // namespace r3nz_export
