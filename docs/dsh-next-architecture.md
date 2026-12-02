# DSH 后续能力的兼容设计选项

当前项目的核心对照、C 重写顺序及切换验收见 [Agent 核心对照与重写设计](dsh-agent-core-redesign.md)。本文保留先前的接口备选记录。

对照仍锁定 `dsh-v0.2.1-rc.3`。本轮只读检查了 HomeView 保存的固定来源清单、
`packages/core/agent-loop` 的 inbox/projection 接缝索引，以及 Dunlin C 当前 Loop、
会话和模型请求路径。下面三项不能仅通过增加事件名称获得 DSH 语义。

## 可改写工具 hooks

当前 `ah_tool_service.check/call` 已是宿主策略接缝，新增的 pre/post 事件只是观察。
推荐新增独立版本化 `ah_tool_pipeline_v1` 服务，不扩大 `ah_hooks`：

1. `pre_execute` 接受不可变调用 ID、名称和参数，返回 allow/deny 或一份新参数；
2. 改写后必须重新走 schema/check/审批，hook 不能降低 permission/effect；
3. pending 保存使用最终参数的摘要，之后任何 hook 都不能改写调用；
4. `post_execute` 只可附加受限的模型上下文，不能把 unknown 改成 success；
5. finalize 后结果冻结，失败 hook 不回滚已经发生的外部效果。

不建议把可改写回调加到现有 `ah_hooks` 尾部；公共结构按值传递，旧二进制宿主与
新运行库之间会产生布局风险。服务 ABI 可按版本查找，缺失时完全保持当前行为。

## 额外上下文 FIFO

推荐以每会话持久队列实现，而不是运行实例里的临时字符串数组。队列项需要稳定
ID、来源、UTF-8 正文、插入顺序和消费状态。建议语义：

- 只在普通模型 step 开始时 claim，参数纠正请求不抢占新项；
- claimed 与本次 model-round 放入同一次快照提交；
- 模型请求未发送可释放 claim；请求已发送但结果不明则保守保留 claimed，恢复时
  不自动重复注入；
- 成功提交 assistant 后标记 consumed；预算不足时按 FIFO 保留，不静默丢弃；
- 上下文是 system/host guidance，不伪造 user 消息。

纯内存 FIFO 实现简单，但进程崩溃会丢项且无法区分“未发送”和“请求结果未知”，
不适合作为 DSH inbox/extra-context 等价实现。

## 异步 inbox

推荐先提供单生产者宿主 API，Loop 仍是唯一会话 owner。外部线程只能 enqueue，
不能直接修改历史或调用模型。每项状态为 inserted → claimed → consumed/discarded，
并映射为观察事件；同一会话回合进行中时只入队，下一安全 step 才 claim。

需要明确的限制包括队列项数、总字节、来源能力、过期/取消、重复 ID、关闭时行为
以及不同模型 profile 是否共享。默认建议按公开 conversation + profile 隔离，拒绝
重复 ID，满队列返回 busy/limit，不覆盖最旧项。

## Append-only 会话迁移

快照继续作为恢复真源。兼容且可回滚的顺序是：

1. **影子日志实验**：仅在新建测试会话写 `.events.tmp`，快照提交成功后追加带
   snapshot generation/hash 的事件；日志失败不改变快照结果，只报告降级。
2. **核对模式**：重放日志生成投影，与同 generation 的快照比较；任何不一致均
   保留快照、隔离日志并报告，不自动修复。
3. **可选双读**：仅对显式标记的新格式会话允许日志恢复；旧 JSON 永远按旧路径读。
4. **切换真源**：需要新的会话格式版本、原子迁移工具、备份、回滚、截断/校验和、
   压缩和并发订阅契约后才能讨论。

需产品决定的选项：日志永久保留还是 checkpoint 后压缩；是否支持分支；订阅的
至少一次或至多一次语义；旧会话是否迁移或永久只读兼容。当前不应默认选择。

## 建议验收顺序

先实现版本化工具 pipeline 服务及其降权负例，再实现持久 inbox/FIFO 状态机，最后
做只对测试会话启用的影子事件日志。每阶段都要覆盖保存失败、请求结果未知、重启、
容量、重复 ID、取消和跨 profile 隔离；真实外部效果与确定性 fixture 分开记录。
