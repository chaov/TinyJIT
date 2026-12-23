# TinyJIT

TinyJIT 是 [QuickJS-NG](https://github.com/quickjs-ng/quickjs/tree/39a6f2e4de51be053328c2b54faf710b7f49ca79) 的可选即时编译器，支持 Linux x86-64 和小端 AArch64。

JavaScript 先由 QuickJS 解释执行。函数调用或循环达到阈值后，TinyJIT 会尝试把热点字节码编译成机器码。正在执行的循环可以中途切换到机器码。遇到类型变化等情况，QuickJS 会从对应的字节码位置继续解释执行。

## 构建

需要 C11 编译器和 CMake 3.18 或更高版本。默认构建只包含解释器，开启 `QJS_ENABLE_JIT` 后，CMake 会下载并校验 [SLJIT](https://github.com/zherczeg/sljit/tree/901c3dc5d3d8c3636d445b8e787d4a2115f981a0)。离线构建时可用 `-DQJS_SLJIT_DIR=/path/to/sljit` 指定该版本的源码目录。

```sh
cmake -S . -B build/tinyjit -DCMAKE_BUILD_TYPE=Release -DQJS_ENABLE_JIT=ON
cmake --build build/tinyjit -j4
```

## 试一下

```sh
build/tinyjit/qjs --jit-stats -e '
  function sum(n) {
    let s = 0;
    for (let i = 0; i < n; i++) s += i;
    return s;
  }
  print(sum(10000));'
```

脚本输出 `49995000`。`--jit-stats` 把统计信息写到标准错误，`iterations` 表示由机器码执行的循环次数。加上 `--jit=off` 再跑一次，求和结果相同，`iterations` 为零。

在 C 程序里，可以用 `JS_SetJITMode()` 切换执行模式，用 `JS_SetJITCacheLimit()` 限制机器码缓存大小。接口见 [quickjs.h](../include/quickjs.h)。

## 测试

安装 Python 3.8 或更高版本后，CTest 会一并运行 JavaScript 差分测试。

```sh
ctest --test-dir build/tinyjit --output-on-failure
build/tinyjit/run-test262 -c tests/tests.conf
```

[QuickJS-NG 原始说明](../README.md) · [MIT 许可证](../LICENSE) · [SLJIT 许可证](https://github.com/zherczeg/sljit/blob/901c3dc5d3d8c3636d445b8e787d4a2115f981a0/LICENSE)
