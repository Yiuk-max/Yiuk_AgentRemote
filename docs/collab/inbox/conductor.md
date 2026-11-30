# conductor 收件箱（append-only）

> 只追加，不修改历史条目。一条一个 `### MSG-xxxx` 块，格式见 [../protocol.md](../protocol.md) §4。
> 指挥处理完一轮后，把已处理条目整块移到 `archive/YYYY-MM-DD/conductor.md`。

