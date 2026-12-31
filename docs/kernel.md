# Cordis-C 嵌入与插件约定

入口在 `include/dunlin/compact/kernel.h`，实现只需 C11 和调用者提供的内存分配器。使用内核不需要文件描述符、网络、JSON 库或事件循环。标准 Linux 装配另外注册传输、时钟、会话与执行服务。

## 上下文和依赖

1. 填写 `ak_platform` 的 `alloc/free`，用 `ak_create` 创建实例，通过 `ak_root` 取得根 Scope。每个实例的服务与事件独立。
2. 用 `ak_plugin` 描述静态插件。设置 `abi = AK_ABI`，声明输出的 `ak_key`、输入的 `ak_dep` 和回调。数组以名称为 NULL 的记录结束。每个键由名字和接口版本组成。同名不同版本可以并存，同一版本只有一个提供者。实例名在该 context 内唯一，最多 256 个实例。
3. `ak_install` 安装到根，`ak_install_in` 将插件挂到父插件的 Scope，`ak_context_of/ak_parent` 查所属对象。父插件在 start 中可以安装子插件；子插件等父插件启动成功才会启动。父插件停用时卸载它的子树，下次启动可重新装配。插件合约、名称、配置、用户数据由调用者保有，必须存活至卸载结束。
4. `init` 执行每个实例的一次性配置检查，此时不能向该 Scope 注册资源。所需服务可用后，内核调用 `start`。可选依赖用 `optional=1` 声明，调用时经 `ak_get` 重新查找，不触发消费者重启。上游的 inject 对象值是 intercept 配置；上游可选服务走显式查找。C 声明把两类访问区分开。
5. `ak_provide` 返回非零撤销令牌。Scope 的输出需在插件中声明。服务表的生命周期至少覆盖注册期，使用方不要跨停用持有裸指针。与 Node Cordis 一致，提供者只有在插件激活后才对 `ak_get` 可见；启动中的插件自己的输出也尚未可见，需在 `start` 成功后查询。依赖声明用于等待与停用排序，调用者可通过 `ak_get` 做上游 `ctx.get` 式的显式可选查询。
6. `ak_on`、`ak_effect`、`ak_provide` 归属当前 Scope。手动 `ak_revoke` 成功一次，重复撤销返回 0。内核按依赖关系停用消费者，清理作用域内逆序注册的资源。对需要自定义注册机制的插件，可在修改注册表前登记一个清理 effect。撤销服务或工具只阻止后续调用，已经写入的文件和已经发起的进程等外部副作用继续有效。
7. `start` 失败会调用 `stop` 清理部分启动，且撤销已有注册，进入 `AK_FAILED`。因此 `stop` 必须接受部分初始化。已安装的失败实例仍可通过 out 取得并卸载。安装时 `init` 失败会调用 `unload` 释放一次性资源，无 Scope 出参。一次安装如果让其他等待插件启动失败，那个消费者的状态是 `AK_FAILED`；装配者检查每个启用插件的 `ak_status`。必需依赖环和结构所有权环在安装时被拒绝。
8. 同一 Context 由一个宿主执行线程串行管理。向模型或工具发起业务调用期间不得销毁其所属 Scope。事件操作仍占用 context 时，`ak_remove/ak_destroy` 返回 `AK_BUSY`；先结束或释放事件再重试。卸载成功即使 Scope 指针失效。重新安装会产生全新的实例。

## 监听器、Future 和返回值

`ak_begin` 固定该次调用的监听器快照。普通监听器保持注册顺序，prepend 监听器在前，后一次 prepend 优先。调用过程中新增监听器在下次分发才生效，移除监听器也不会从已有快照抹去其回调。因此回调及其 user 需要活到该事件释放为止。事件 payload 是不透明的借用指针，由事件域另行定义。

与 Node Cordis 一致，插件 `start` 期间注册的监听器可在同一 `start` 发出的 `emit` 中被调用；`stop`/`unload`/清理回调期间仍禁止重入事件（C 生命周期的显式安全边界）。

| 模式 | 行为 |
|---|---|
| emit | 按顺序启动，忽略普通返回值与已启动 Future，同步错误停止余下调用。 |
| bail | 同步检查返回值，undefined/null/false 继续，0、空字符串、Future 都短路。返回 Future 本身，不检查它未来的值。 |
| serial | 启动一个监听器，等其结果后再检查同一短路规则。非阻塞宿主用 poll 驱动后续监听器。 |
| parallel | 按注册顺序启动全部监听器，等待所有 Future。失败仍等待其他任务，结束后可按注册顺序用 ak_event_error 取各个错误。 |
| waterfall | 最外层先运行。监听器可不调用 next 来截断，或使用 ak_next_call 进入下一层并变换返回值。链尾执行 inner。重复 next 消耗同一剩余链；耗尽后再次到达 inner。Future 回调可在被轮询时调用 next，事件操作保持链的所有权。 |

`ak_poll` 返回 0 表示等待，1 表示最终结果，-1 表示参数错误。`ak_event_release` 释放本次快照。可用 `ak_dispatch` 一次性执行并在需要时调用 `pump`，最终返回 `ak_result`。阻塞接口的 waterfall 会等待外层 Future。要自己安排等待时用 begin/poll。未来外壳可以把 poll 集成到自己的调度器。

返回 Future 的监听器负责启动和管理异步任务。调度器驱动延时/I/O，Future 必须通过 poll 返回结果或错误。emit 所忽略的 Future 由监听器所在的插件或宿主自行持有和回收，单凭返回一个轮询函数不会自动创建后台线程。阻塞调用有未决任务而宿主没有 pump 时明确报错。字符串、错误文本、Future 用户数据由生产者管理。next 只能在所属监听器调用或该监听器 Future 的 poll 中使用，禁止在事件释放后由后台任务调用。需要中途放弃时由宿主取消并收回底层工作，再释放操作。适配器应向各自的 I/O 注入 deadline。

## 与固定版本的验证范围

Linux ARM64 真实 Cordis 与 C 分别运行异步 emit、串行短路、并行乱序结束与错误聚合、同步 bail、延迟调用 next 的 waterfall、截断与二次 next、服务依赖停用重启及监听器清理。两边输出逐字节比较。生成命令如下，DSH_SOURCE 指向固定 commit 的检出，Node 24.9.0 仅运行参照。输入文件逐一用 SHA-256 校验；脚本仅在临时目录改写包入口解析，保留官方 TS 运行源。清单与结果在 `tests/cordis`。

当前 `tests/cordis/expected.trace` 还包含两组启动期用例：`self:*` 区分服务在启动中、激活后和撤销后的可见性；
`start:*` 记录同一监听器在启动中和启动完成后接收事件、卸载后不再接收。它们是新增对照项，不计入[历史基线](baseline.md)的 43 行记录。

```sh
DSH_SOURCE=/path/to/deepseek-harness NODE=/path/to/node sh tests/cordis/run-reference.sh > /tmp/reference.trace
diff -u tests/cordis/expected.trace /tmp/reference.trace
cc -std=c11 -Wall -Wextra -Werror -Iinclude dunlin-compact/kernel/kernel.c tests/kernel.c -o /tmp/kernel-test
/tmp/kernel-test
/tmp/kernel-test --trace > /tmp/c.trace
diff -u /tmp/reference.trace /tmp/c.trace
```

C 独有的测试覆盖必需/可选依赖、接口版本、重复注册、父子所有权、失败的初始化/启动、清理回调、依赖环、逐处分配失败、撤销两次及事件未结束时的卸载拒绝。测试不能证明任意第三方插件与 TS 兼容。C 将 JS 值映射为有限的 tag，并使用显式调度，未移植微任务队列、任意 JS 对象/Proxy、装饰器、once 弱绑定、按 thisArg 的过滤、命名服务隔离、intercept 覆盖、服务就绪谓词、热更新、异步生命周期与任意嵌套 effect 生成器。生命周期回调期间禁止外部重入卸载；此处与上游可等待的 reentrant disposal 不同。
