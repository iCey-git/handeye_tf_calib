# 快速诊断卡片

## ⚠️ 最新问题修复（2026-01-29）

**Recursive Mutex Deadlock 已修复！**

之前的问题：GUI 线程在调用标定函数时试图两次获取同一互斥锁 → 死锁 → 画面冻结

修复方案：在调用标定函数前释放互斥锁

已编译完成，可立即测试。

## 标定卡死时的快速诊断

按以下顺序按C键后看到的日志来诊断：

### 如果看到这个日志序列

| 日志 | 说明 | 下一步 |
|-----|------|------|
| ✓ `[CALIB] Setting calibration_in_progress=true` | 标定初始化成功 | 继续看下一条 |
| ✓ `[CALIB] Starting calibration in background thread...` | 后台线程已触发 | 继续看下一条 |
| ✓ `[CALIB] Waiting for detection threads to finish...` | 等待检测线程 | 应该 <2 秒内看到下一条 |
| ✓ `[CALIB] Detection threads should be done now` | 检测线程完成 | 继续看下一条 |
| ✓ `[CALIB] About to acquire samples_mutex_...` | 准备获取锁 | 应该立即看到下一条 |
| ✗ **卡住，无下一条日志** | **死锁！** | 见下表 |

### 如果卡死在某个位置的诊断

| 卡死位置 | 原因 | 症状 | 快速修复 |
|--------|------|------|---------|
| `Waiting for detection threads...` | 检测线程耗时 | 等待 >2s 无进展 | 稍等再试，或 Ctrl+C 重试 |
| `About to acquire samples_mutex_` | 互斥锁被占用 | 长期卡住 | 检测线程可能卡住，重启节点 |
| `Got samples_mutex_...` 之后 | 数据复制异常 | 看到锁获取但卡住 | 检查样本数据，可能已损坏 |
| `Calibration thread started...` | OpenCV计算中 | CPU占用 >50% | **正常！耐心等待 5-30s** |
| **没有看到任何`[CALIB]`日志** | 代码未更新 | 按C后无新日志 | 运行 `colcon build --symlink-install` |

## 关键指标

```bash
# 1. 检查是否看到了锁日志（诊断互斥锁是否有问题）
grep '\[CALIB\].*mutex\|\[DETECT\].*mutex' calibration_test.log

# 2. 检查CPU是否在工作（判断是否真的卡死还是在计算）
ps aux | grep handeye_tf_node | grep -v grep

# 3. 查看完整的标定过程（时间戳显示各阶段耗时）
grep '\[CALIB\]' calibration_test.log
```

## 决策树

```
按下C键
  ↓
是否看到 [CALIB] Setting calibration_in_progress=true ?
  ├─ 否 → 代码未更新（运行 colcon build）
  └─ 是 → 继续
      ↓
    是否看到 [CALIB] Starting calibration in background thread... ?
      ├─ 否 → 设置标志时卡住（系统问题？）
      └─ 是 → 继续
          ↓
        是否看到 [CALIB] About to acquire samples_mutex_... ?
          ├─ 否 → 等待检测线程时卡住（正常，可能需要等待）
          └─ 是 → 继续
              ↓
            是否看到 [CALIB] Got samples_mutex_, copying data... ?
              ├─ 否 → 死锁！（检测线程持有锁）
              │       → 解决：重启节点
              └─ 是 → 继续
                  ↓
                是否看到 [CALIB] Data copied, launching background thread... ?
                  ├─ 否 → 数据复制异常（系统问题）
                  └─ 是 → 继续
                      ↓
                    是否看到 [CALIB] Calibration thread started... ?
                      ├─ 否 → 线程创建失败（系统资源问题）
                      └─ 是 → 继续
                          ↓
                        是否看到 [CALIB] calibrateRobotWorldHandEye completed... ?
                          ├─ 否 → OpenCV计算中（CPU >50%？）
                          │       └─ 是 → 正常！继续等待（可能30秒）
                          │       └─ 否 → 算法卡死（样本质量差？重新采样）
                          └─ 是 → 继续
                              ↓
                            是否看到 [CALIB] ===== Calibration DONE ... ?
                              ├─ 否 → YAML写入失败（检查/tmp权限）
                              └─ 是 → 成功！✓
```

## 常见修复

| 问题 | 命令 | 预期结果 |
|------|------|--------|
| 代码不是最新 | `colcon build --symlink-install --force-cmake-configure` | 看到所有[CALIB]日志 |
| 检测线程堆积 | `ps aux \| grep handeye_tf` → 线程数 <100 | 线程数正常 |
| 权限问题 | `chmod 777 /tmp` | 生成YAML文件 |
| 样本质量差 | 重新采样，保证棋盘清晰 | 标定快速完成 |
| 彻底重置 | `pkill handeye_tf_node; sleep 1; ros2 launch ...` | 正常启动 |

## 日志收集命令

如果需要报告问题，运行这些命令：

```bash
# 保存完整日志
ros2 launch handeye_tf_calib handeye_tf.launch.py 2>&1 | tee full_log.txt &

# 采样→标定→提取关键日志
grep '\[CALIB\]\|\[DETECT\]\|Calibrate key\|Threads' full_log.txt > debug_summary.txt

# 包含时间戳的日志
tail -100 full_log.txt > last_100_lines.txt
```

## 最后一招

如果仍然无法解决：

```bash
# 1. 完全清除旧编译
rm -rf /home/hj/handeye_tf_calib/build /home/hj/handeye_tf_calib/install

# 2. 重新编译
colcon build --symlink-install

# 3. 源代码并运行
source install/setup.bash
ros2 launch handeye_tf_calib handeye_tf.launch.py 2>&1 | tee fresh_test.log &

# 4. 重新采样、标定
# (按SPACE×20，然后按C)

# 5. 检查日志
grep '\[CALIB\]' fresh_test.log
```
