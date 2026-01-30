#!/bin/bash

# Simple test script to verify the GUI handeye calibration node

echo "=================================="
echo "HandEye Calibration GUI Test"
echo "=================================="
echo ""

# Check if ROS 2 is installed
if ! command -v ros2 &> /dev/null; then
    echo "Error: ROS 2 is not installed or not in PATH"
    exit 1
fi

echo "Sourcing ROS environment..."
source /opt/ros/humble/setup.bash

echo "Building package..."
cd /home/hj/handeye_tf_calib
colcon build --symlink-install

if [ $? -ne 0 ]; then
    echo "Build failed!"
    exit 1
fi

echo ""
echo "Build successful!"
echo ""
echo "To test the GUI node:"
echo "1. Source the workspace: source install/setup.bash"
echo "2. Launch the node: ros2 launch handeye_tf_calib handeye_tf.launch.py"
echo "3. GUI Controls:"
echo "   - SPACE: Save current frame when target is detected"
echo "   - C: Manually trigger calibration"
echo "   - R: Reset all samples"
echo "   - ESC: Exit"
echo ""
echo "For detailed usage instructions, see GUI_USAGE.md"
