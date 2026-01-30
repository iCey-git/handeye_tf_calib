# 标定调试指南

## 问题诊断

如果在按下C键进行标定后出现长时间无响应，使用本指南来追踪问题。

## 新增调试日志（V2 - 包含锁诊断）

代码已更新，添加了详细的调试标记 `[CALIB]` 和 `[DETECT]`，可以清晰地看到标定的各个阶段和互斥锁的获取情况：

### 标定流程中的日志输出顺序

```
[INFO] Calibrate key pressed.
    ↓
[CALIB] Setting calibration_in_progress=true
    ↓
[CALIB] Starting calibration in background thread...
    ↓
[CALIB] Waiting for detection threads to finish...
    ↓
[CALIB] Detection threads should be done now
    ↓
[CALIB] About to acquire samples_mutex_...
    ↓ (如果这里卡住，说明 [DETECT] 线程持有锁)
[CALIB] Got samples_mutex_, copying data...
    ↓
[CALIB] Released samples_mutex_ after copying data
    ↓
[CALIB] Data copied, launching background thread with XX samples
    ↓
[CALIB] Calibration thread started, calling calibrateRobotWorldHandEye with XX samples...
    ↓
    (等待OpenCV calibrateRobotWorldHandEye计算, 耗时5-30秒)
    ↓
[CALIB] calibrateRobotWorldHandEye completed successfully
    ↓
[CALIB] Calibration computation complete, writing results...
    ↓
    (写入YAML文件)
    ↓
[CALIB] Setting calibration_in_progress=false
    ↓
[CALIB] ===== Calibration DONE ===== Saved to: /tmp/handeye_result.yaml
```

### 同时还会看到检测线程的日志

```
[DETECT] About to acquire samples_mutex_
[DETECT] Got samples_mutex_
[DETECT] Already calibrated, returning   (如果已标定)
```

## 测试步骤

### 1. 运行节点并重定向日志

```bash
# 终端1：启动节点（重定向stderr以捕获ROS日志）
ros2 launch handeye_tf_calib handeye_tf.launch.py 2>&1 | tee calibration_test.log
```

### 2. 采样（收集20个样本）

- 在GUI窗口中移动标定板至不同位置、角度
- 每次按 **SPACE** 键手动保存样本
- 观察日志输出 "Sample X saved. [X/20 total samples]"
- 重复直到看到 "[20/20 samples]" 提示

### 3. 执行标定

- 按 **C** 键启动标定
- **重要：观察日志输出的详细信息**

## 问题诊断树

### 场景1：看不到任何[CALIB]日志

**症状**：按C后没有任何新日志输出

**原因可能**：
1. 样本数不足（检查是否真的有20个样本）
2. 代码未重新编译（使用了旧二进制）

**解决**：
```bash
# 确认重新编译
cd /home/hj/handeye_tf_calib
colcon build --symlink-install --force-cmake-configure

# 确保使用新编译的二进制
source install/setup.bash
ros2 launch handeye_tf_calib handeye_tf.launch.py
```

### 场景2：看到前两个日志，然后卡住

```
[CALIB] Setting calibration_in_progress=true
[CALIB] Starting calibration in background thread...
(然后无输出)
```

**症状**：卡在数据复制阶段

**原因可能**：
1. 数据复制出现死锁
2. 样本数据状态异常

**调试**：
```bash
# 检查进程状态
ps aux | grep handeye_tf_node

# 查看线程数
cat /proc/$(pgrep handeye_tf_node)/status | grep Threads
```

### 场景3：看到数据复制，然后卡住

```
[CALIB] Data copied, launching background thread with 20 samples
(然后无输出)
```

**症状**：后台线程未启动或启动失败

**原因可能**：
1. 线程创建失败
2. Lambda捕获参数异常

**调试**：
- 此情况不应该发生，如果出现请检查系统内存和线程资源

### 场景4：看到线程启动，然后长时间卡住

```
[CALIB] About to acquire samples_mutex_...
(然后无输出，长时间卡死)
```

**症状**：互斥锁死锁！标定线程无法获取锁

**原因分析**：
1. **最可能**：检测线程持有 `samples_mutex_` 并卡住
   - 这通常发生在 `process_frame()` 中
   - 可能是 OpenCV 检测函数卡住了
   
2. **次可能**：其他GUI线程也在竞争锁

**调试**：
```bash
# 1. 查看是否有[DETECT]日志显示检测线程在竞争锁
grep '\[DETECT\]\|\[CALIB\]' calibration_test.log

# 2. 如果看到 "[DETECT] About to acquire samples_mutex_" 后无法获取
# 说明是检测线程卡在获取锁上

# 3. 监控线程状态（注意线程数）
watch -n 1 'cat /proc/$(pgrep handeye_tf_node)/status | grep Threads'

# 4. 如果线程数不断增加，说明新的检测线程在不断创建
```

**解决方案**：
- 这个版本已经修复：添加了 100ms 等待确保检测线程完成
- 同时添加了锁获取的详细日志来诊断

### 场景4-B：卡在"Waiting for detection threads to finish"

### 场景5：看到线程启动，然后长时间卡住（OpenCV计算）

```
[CALIB] Calibration thread started, calling calibrateRobotWorldHandEye with 20 samples...
(卡住30秒以上没有下一条日志)
```

**症状**：`cv::calibrateRobotWorldHandEye()` 执行中

**原因分析**：
1. **正常情况**：OpenCV正在进行复杂计算，可能耗时5-30秒
   - 这是正常的，耐心等待
   
2. **异常情况**：算法陷入数值问题或无限循环
   - 样本质量差（参考点分布不均）
   - 参考点跟踪不准确

**如何判断是否卡死**：
```bash
# 在另一个终端，监控进程CPU使用
watch -n 1 'ps aux | grep handeye_tf_node'

# 如果CPU使用率很低(<1%)，说明确实卡死
# 如果CPU使用率正常(50-100%)，说明正在计算
```

**解决**：
- 如果CPU高，继续等待（可能需要1-2分钟）
- 如果CPU低，按Ctrl+C杀死进程，重新采样

### 场景6：看到完成日志，没有DONE

```
[CALIB] calibrateRobotWorldHandEye completed successfully
[CALIB] Calibration computation complete, writing results...
(然后卡住，无法看到DONE)
```

**症状**：OpenCV计算成功，但YAML写入失败

**原因可能**：
1. `/tmp` 目录权限问题
2. 磁盘空间不足
3. YAML写入异常

**调试**：
```bash
# 检查/tmp权限
ls -ld /tmp

# 检查磁盘空间
df -h /tmp

# 检查是否成功生成YAML
ls -lh /tmp/handeye_result.yaml
cat /tmp/handeye_result.yaml
```

## 关键时间指标

标定过程中，各阶段的预期耗时：

| 阶段 | 预期时间 | 说明 |
|------|--------|------|
| 从C按下到线程启动 | <100ms | 同步代码 |
| 从启动到calibrateRobotWorldHandEye开始 | <50ms | 参数准备 |
| calibrateRobotWorldHandEye计算 | **5-30秒** | **这是最耗时的阶段** |
| YAML写入 | <100ms | 很快 |
| 总耗时 | **5-30秒** | 整个标定流程 |

> **重要**：如果在"Calibration thread started"后卡住超过30秒，可能存在问题

## 实际测试命令

### 快速测试（少样本模式）

修改配置以快速测试：

```bash
# 编辑配置
nano /home/hj/handeye_tf_calib/config/handeye_tf.yaml

# 改为：
# min_samples: 10  # 从20改为10，快速测试

colcon build --symlink-install
source install/setup.bash
ros2 launch handeye_tf_calib handeye_tf.launch.py 2>&1 | tee test.log
```

采样10个样本后按C，观察日志。

### 完整测试（正式模式）

```bash
# 配置为正式值
nano /home/hj/handeye_tf_calib/config/handeye_tf.yaml
# min_samples: 20

colcon build --symlink-install
source install/setup.bash
ros2 launch handeye_tf_calib handeye_tf.launch.py 2>&1 | tee test.log

# 等待标定完成后，检查结果
cat /tmp/handeye_result.yaml
```

## 日志分析工具

### 提取所有[CALIB]日志

```bash
grep '\[CALIB\]' calibration_test.log
```

### 计算各阶段耗时

```bash
# 提取时间戳
grep '\[CALIB\]' calibration_test.log | awk '{print $2, $NF}'
```

### 查看完整的标定流程

```bash
# 显示标定相关的所有日志
grep -E 'Calibrate|CALIB|Starting|Done' calibration_test.log
```

## 问题报告模板

如果遇到问题，请收集以下信息：

```
问题描述：[简述现象]

卡住位置：
□ 没有[CALIB]日志
□ 卡在Setting calibration_in_progress
□ 卡在Data copied
□ 卡在Calibration thread started
□ 卡在calibrateRobotWorldHandEye completed
□ 其他___________

系统信息：
- Ubuntu版本: $(lsb_release -ds)
- ROS版本: $(ros2 --version)
- 样本数: __个
- 卡住时长: __秒

完整日志（使用以下命令获取）：
grep '\[CALIB\]\|\[INFO\]' calibration_test.log > debug_log.txt
```

## 解决方案总结

| 问题 | 快速修复 | 验证方法 |
|------|--------|--------|
| 代码未更新 | `colcon build --force-cmake-configure` | 看到[CALIB]日志 |
| 样本不足 | 重新采样，按SPACE 20次 | 日志显示[20/20] |
| OpenCV计算缓慢 | 等待（正常，可能30秒） | 监控CPU占用 |
| 权限问题 | `chmod 777 /tmp` | 生成YAML文件 |
| 数据异常 | 重新启动节点，重新采样 | 新的YAML内容 |

## 下一步

标定完成后，验证结果：

```bash
# 1. 检查文件是否存在
test -f /tmp/handeye_result.yaml && echo "YAML文件存在" || echo "YAML文件不存在"

# 2. 检查内容格式
cat /tmp/handeye_result.yaml | head -20

# 3. 验证关键参数
grep -E 'R_camera2gimbal|t_camera2gimbal|R_board2world|t_board2world' /tmp/handeye_result.yaml
```

## 联系支持

如果问题仍未解决，请：
1. 收集完整的日志（上述命令输出）
2. 说明卡住的具体位置（对应哪个[CALIB]日志）
3. 提供系统信息和样本数据情况
