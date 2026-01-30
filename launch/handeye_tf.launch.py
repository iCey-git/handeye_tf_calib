from launch import LaunchDescription
from launch_ros.actions import Node
from ament_index_python.packages import get_package_share_directory
import os

def generate_launch_description():
    pkg = get_package_share_directory("handeye_tf_calib")
    params = os.path.join(pkg, "config", "handeye_tf.yaml")

    return LaunchDescription([
        Node(
            package="handeye_tf_calib",
            executable="handeye_tf_node",
            name="handeye_tf_node",
            output="screen",
            parameters=[params],
        )
    ])
