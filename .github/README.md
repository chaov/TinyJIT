# TinyJIT

TinyJIT 是 [QuickJS-NG](https://github.com/quickjs-ng/quickjs/tree/39a6f2e4de51be053328c2b54faf710b7f49ca79) 的可选即时编译器，支持 Linux x86-64 和小端 AArch64。它将热点函数和循环编译为机器码，适合数值计算、数组遍历等类型稳定的代码。频繁切换调用目标的代码可能仍以解释执行为主。

## 执行架构

```mermaid
flowchart TD
    VM[QuickJS 字节码解释器] -->|函数入口或循环回边| Hot[TinyJIT 热点检测]
    Hot -->|继续解释执行| VM
    Hot -->|缓存命中| Cache[机器码缓存]
    Hot -->|触发编译| SSA[构建有类型的 SSA 并优化]
    SSA --> Emit[分配寄存器并调用 SLJIT 生成机器码]
    Emit -->|安装| Cache
    Cache -->|入口检查通过| Native[执行机器码]
    Cache -->|入口检查失败| VM
    Native -->|函数完成| Done[返回调用方]
    Native -.->|回退到解释器| Restore[恢复解释器状态]
    Restore -.->|继续执行| VM
```

一个函数即使只调用一次，里面的长循环也能在运行中切换到机器码（OSR）。如果执行时发现变量类型与编译时的假设不符，TinyJIT 会恢复局部变量和操作数栈，让解释器从对应的字节码位置继续执行。

## 构建

需要 C11 编译器和 CMake 3.18 或更高版本。默认构建只包含解释器，开启 `QJS_ENABLE_JIT` 后，CMake 会下载并校验 [SLJIT](https://github.com/zherczeg/sljit/tree/901c3dc5d3d8c3636d445b8e787d4a2115f981a0)。离线构建时可用 `-DQJS_SLJIT_DIR=/path/to/sljit` 指定该版本的源码目录。

```sh
cmake -S . -B build/tinyjit -DCMAKE_BUILD_TYPE=Release -DQJS_ENABLE_JIT=ON
cmake --build build/tinyjit -j4
```

## 运行

```sh
build/tinyjit/qjs --jit-stats -e '
  function sum(n) {
    let s = 0;
    for (let i = 0; i < n; i++) s += i;
    return s;
  }
  print(sum(10000));'
```

脚本输出 `49995000`。`--jit-stats` 将统计信息写到标准错误，`iterations` 表示由机器码执行的循环次数。使用 `--jit=off` 时，求和结果相同，`iterations` 为零。

| 选项 | 含义 |
| --- | --- |
| `--jit=on` | 启用热点编译，JIT 构建的默认模式 |
| `--jit=profile` | 采集运行时反馈，保留解释执行 |
| `--jit=off` | 关闭 JIT |
| `--jit-threshold=N` | 设置函数调用和循环回边的热点阈值，默认 1024 |
| `--jit-cache-size=N` | 限制机器码页的总字节数，默认 4 MiB |
| `--jit-compile-budget=N` | 限制当前运行时的编译尝试次数 |

## C 嵌入

[示例程序](../examples/tinyjit.c) 用 `JS_SetJITMode()` 启用 JIT，用 `JS_SetJITCacheLimit()` 限制机器码缓存，并通过 `JS_GetJITStats()` 读取统计信息。接口定义见 [quickjs.h](../include/quickjs.h)。

```sh
cc -Iinclude examples/tinyjit.c build/tinyjit/libqjs.a -lm -ldl -pthread -o build/tinyjit/embed
build/tinyjit/embed
```

## 测试与基准

配置 CMake 时检测到 Python 3.8 或更高版本，CTest 会一并运行 JavaScript 差分测试。

```sh
(cd build/tinyjit && ctest --output-on-failure)
build/tinyjit/run-test262 -c tests/tests.conf
python3 benchmarks/tinyjit/compare.py build/tinyjit/qjs
```

[微基准](../benchmarks/tinyjit/kernels.js)覆盖整数、浮点数、数组、TypedArray、函数调用、对象、字符串和动态方法调用。每项默认运行 6 组，每组在独立进程中交替运行 `off` 和 `on`，各预热一次后计时并核对结果。`off/on` 是两种模式的耗时中位数之比，大于 1 表示开启 JIT 更快。使用 `--json` 可查看全部样本。

[QuickJS-NG 原始说明](../README.md) · [MIT 许可证](../LICENSE) · [SLJIT 许可证](https://github.com/zherczeg/sljit/blob/901c3dc5d3d8c3636d445b8e787d4a2115f981a0/LICENSE)
