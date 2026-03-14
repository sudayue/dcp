#!/usr/bin/env python3
"""
bellhop 传播损失端到端测试脚本 (Python 版本)

使用方法:
    python test_bellhop_tl.py [选项]

选项:
    -h, --host HOST       Master 服务地址 (默认: 127.0.0.1)
    -p, --port PORT       Master 服务端口 (默认: 8080)
    -c, --config FILE     配置文件路径 (默认: config_example.json)
    -o, --output DIR      输出目录 (默认: ./output)
    -w, --wait SECONDS    轮询等待间隔 (默认: 2)
    -t, --timeout SECONDS 总超时时间 (默认: 120)
    --help                显示帮助信息

参数修改:
    --freq FREQ           设置频率 (Hz)
    --src-depth DEPTH     设置声源深度 (m)
    --recv-depth START,END,N  设置接收深度范围
    --recv-range START,END,N  设置接收距离范围 (km)
    --angles START,END,N  设置声线角度范围 (度)
"""

import argparse
import json
import os
import shutil
import sys
import time
from pathlib import Path
from typing import Any, Dict, Optional, Tuple

try:
    import requests
except ImportError:
    print("错误: 缺少 requests 库")
    print("请安装: pip install requests")
    sys.exit(1)


class Colors:
    """终端颜色"""
    RED = '\033[0;31m'
    GREEN = '\033[0;32m'
    YELLOW = '\033[1;33m'
    BLUE = '\033[0;34m'
    NC = '\033[0m'

    @classmethod
    def red(cls, text: str) -> str:
        return f"{cls.RED}{text}{cls.NC}"

    @classmethod
    def green(cls, text: str) -> str:
        return f"{cls.GREEN}{text}{cls.NC}"

    @classmethod
    def yellow(cls, text: str) -> str:
        return f"{cls.YELLOW}{text}{cls.NC}"

    @classmethod
    def blue(cls, text: str) -> str:
        return f"{cls.BLUE}{text}{cls.NC}"


class BellhopTLTester:
    """bellhop 传播损失测试器"""

    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = 8080,
        output_dir: str = "./output",
        wait_interval: float = 2.0,
        timeout: float = 120.0,
    ):
        self.host = host
        self.port = port
        self.base_url = f"http://{host}:{port}/api/v1"
        self.output_dir = Path(output_dir)
        self.wait_interval = wait_interval
        self.timeout = timeout

    def check_service(self) -> bool:
        """检查服务是否可用"""
        try:
            # 使用 /api/v1/algorithms 或 /health 作为就绪检查（/jobs 路径不存在）
            response = requests.get(
                f"{self.base_url}/algorithms",
                timeout=5
            )
            return response.status_code < 500
        except requests.exceptions.RequestException:
            return False

    def submit_job(self, config: Dict[str, Any]) -> str:
        """提交任务并返回 jobId"""
        url = f"{self.base_url}/jobs/submit"
        
        print(Colors.blue("正在提交任务..."))
        
        # 构建 API 请求格式：algorithm 与 input_payload 必填
        import json
        request_body = {
            "algorithm": "bellhop-tl",
            "input_payload": json.dumps(config, ensure_ascii=False)
        }
        
        response = requests.post(
            url,
            json=request_body,
            headers={"Content-Type": "application/json"}
        )
        
        if response.status_code != 200:
            print(Colors.red(f"提交失败: HTTP {response.status_code}"))
            print(json.dumps(response.json(), indent=2, ensure_ascii=False))
            sys.exit(1)
        
        result = response.json()
        # 支持多种格式: {job_id: ...}, {data: {job_id: ...}}, {jobId: ...}
        job_id = result.get("job_id") or result.get("data", {}).get("job_id") or result.get("jobId") or result.get("data", {}).get("jobId")
        
        if not job_id:
            print(Colors.red("错误: 无法获取 jobId"))
            print(json.dumps(result, indent=2, ensure_ascii=False))
            sys.exit(1)
        
        print(Colors.green("任务已提交"))
        print(f"  Job ID: {job_id}")
        
        return job_id

    def query_job(self, job_id: str) -> Dict[str, Any]:
        """查询任务状态"""
        url = f"{self.base_url}/jobs/status?job_id={job_id}"
        response = requests.get(url)
        
        if response.status_code != 200:
            print(Colors.red(f"查询失败: HTTP {response.status_code}"))
            return {}
        
        return response.json()

    def wait_for_completion(self, job_id: str) -> bool:
        """等待任务完成"""
        print(Colors.blue("等待任务完成..."))
        
        start_time = time.time()
        
        while True:
            elapsed = time.time() - start_time
            
            if elapsed > self.timeout:
                print(Colors.red(f"错误: 任务超时 ({self.timeout}秒)"))
                return False
            
            result = self.query_job(job_id)
            # 支持多种格式
            status = result.get("status") or result.get("data", {}).get("status", "UNKNOWN")
            progress = result.get("progress") or result.get("data", {}).get("progress", 0)
            
            print(
                f"\r{Colors.yellow(f'状态: {status} | 进度: {progress}% | 等待: {round(elapsed * 1000)}ms')}  ",
                end=""
            )
            
            if status == "SUCCESS":
                print()
                print(Colors.green("任务完成!"))
                return True
            elif status in ("FAILED", "REJECTED"):
                print()
                print(Colors.red(f"任务失败: {status}"))
                print(json.dumps(result, indent=2, ensure_ascii=False))
                return False
            
            time.sleep(self.wait_interval)

    def get_result(self, job_id: str) -> Optional[Path]:
        """获取结果文件"""
        result = self.query_job(job_id)
        # 支持多种格式
        result_ref = result.get("result_ref") or result.get("data", {}).get("result_ref") or result.get("resultRef") or result.get("data", {}).get("resultRef")
        
        if not result_ref:
            print(Colors.yellow("警告: 未找到结果文件路径"))
            return None
        
        print(Colors.green(f"结果文件: {result_ref}"))
        
        result_path = Path(result_ref)
        if not result_path.exists():
            print(Colors.red(f"错误: 结果文件不存在: {result_ref}"))
            return None
        
        # 创建输出目录
        self.output_dir.mkdir(parents=True, exist_ok=True)
        
        # 复制结果文件
        output_file = self.output_dir / f"result_{job_id}.json"
        shutil.copy(result_path, output_file)
        print(Colors.green(f"结果已保存: {output_file}"))
        
        # 显示结果摘要
        self._show_summary(output_file)
        
        return output_file

    def _show_summary(self, result_file: Path) -> None:
        """显示结果摘要"""
        with open(result_file, "r") as f:
            data = json.load(f)
        
        print()
        print(Colors.blue("=== 结果摘要 ==="))
        
        tl_list = data.get("tlList", [])
        summary_tl_list = []
        for entry in tl_list:
            tl = entry.get("tl", {})
            summary_tl_list.append({
                "freq": entry.get("freq"),
                "source_count": len(tl.get("sz", [])),
                "depth_count": len(tl.get("rz", [])),
                "range_count": len(tl.get("rr", [])),
            })
        summary = {
            "taskId": data.get("taskId"),
            "status": data.get("status"),
            "tlList": summary_tl_list,
        }
        
        print(json.dumps(summary, indent=2, ensure_ascii=False))
        
        # 显示部分 TL 值（取第一个 tlList 项）
        if tl_list:
            tl = tl_list[0].get("tl", {})
            values = tl.get("values", [])
            if values and values[0]:
                print()
                print(Colors.blue("=== 传播损失示例 (前5个距离点) ==="))
                first_row = values[0][0][:5] if values[0] else []
                print(f"深度 {tl['rz'][0] if tl.get('rz') else 0}m 处: {first_row}")


def parse_range(value: str) -> Tuple[float, float, int]:
    """解析范围参数 (START,END,N)"""
    parts = value.split(",")
    if len(parts) != 3:
        raise argparse.ArgumentTypeError(
            f"范围格式错误: {value}，应为 START,END,N"
        )
    return float(parts[0]), float(parts[1]), int(parts[2])


def modify_config(
    config: Dict[str, Any],
    args: argparse.Namespace
) -> Dict[str, Any]:
    """根据命令行参数修改配置"""
    
    bellhop = config.setdefault("bellhop", {})
    
    if args.freq is not None:
        bellhop["freq"] = args.freq
    
    if args.src_depth is not None:
        bellhop["SrcDepth"] = [args.src_depth]
    
    if args.recv_depth is not None:
        start, end, n = args.recv_depth
        bellhop["RecvDepth"] = {"Start": start, "End": end, "NRz": n}
    
    if args.recv_range is not None:
        start, end, n = args.recv_range
        bellhop["RecvRange"] = {"Start": start * 1000, "End": end * 1000, "NRr": n}
    
    if args.angles is not None:
        start, end, n = args.angles
        bellhop["Angles"] = {"Start": start, "End": end, "NumRays": n}
    
    return config


def main():
    parser = argparse.ArgumentParser(
        description="bellhop 传播损失端到端测试脚本",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
示例:
  # 使用默认配置测试
  python test_bellhop_tl.py

  # 指定服务地址和端口
  python test_bellhop_tl.py --host 192.168.1.100 -p 9090

  # 修改频率和声源深度
  python test_bellhop_tl.py --freq 200 --src-depth 50

  # 修改接收范围
  python test_bellhop_tl.py --recv-range="0,20,201"

  # 修改角度范围 (注意: 负数需用等号)
  python test_bellhop_tl.py --angles="-20,20,500"

  # 使用自定义配置文件
  python test_bellhop_tl.py -c my_config.json
        """
    )
    
    # 连接参数
    parser.add_argument("--host", default="127.0.0.1",
                        help="Master 服务地址 (默认: 127.0.0.1)")
    parser.add_argument("-p", "--port", type=int, default=8710,
                        help="Master 服务端口 (默认: 8710)")
    parser.add_argument("-c", "--config", default=None,
                        help="配置文件路径 (默认: config_example.json)")
    parser.add_argument("-o", "--output", default="./output",
                        help="输出目录 (默认: ./output)")
    parser.add_argument("-w", "--wait", type=float, default=0.01,
                        help="轮询等待间隔 (默认: 0.01秒)")
    parser.add_argument("-t", "--timeout", type=float, default=120.0,
                        help="总超时时间 (默认: 120秒)")
    
    # 参数修改
    parser.add_argument("--freq", type=float, default=None,
                        help="设置频率 (Hz)")
    parser.add_argument("--src-depth", type=float, default=None,
                        help="设置声源深度 (m)")
    parser.add_argument("--recv-depth", type=parse_range, default=None,
                        help="设置接收深度范围 (START,END,N)")
    parser.add_argument("--recv-range", type=parse_range, default=None,
                        help="设置接收距离范围 (START,END,N) 单位: km")
    parser.add_argument("--angles", type=parse_range, default=None,
                        help="设置声线角度范围 (START,END,N) 单位: 度")
    
    args = parser.parse_args()
    
    # 打印标题
    print(Colors.blue("=" * 50))
    print(Colors.blue("  bellhop 传播损失端到端测试"))
    print(Colors.blue("=" * 50))
    print()
    
    # 确定配置文件路径
    script_dir = Path(__file__).parent
    if args.config:
        config_file = Path(args.config)
    else:
        # 默认使用可读性好的 bellhop 配置文件
        config_file = script_dir / "bellhop_config.json"
    
    if not config_file.exists():
        print(Colors.red(f"错误: 配置文件不存在: {config_file}"))
        print(Colors.yellow("提示: 请使用 bellhop_config.json 或指定配置文件"))
        sys.exit(1)
    
    # 读取配置
    with open(config_file, "r") as f:
        config = json.load(f)
    
    # 修改配置
    config = modify_config(config, args)
    
    print(Colors.blue(f"配置文件: {config_file}"))
    print(Colors.blue(f"服务地址: {args.host}:{args.port}"))
    print()
    
    # 创建测试器
    tester = BellhopTLTester(
        host=args.host,
        port=args.port,
        output_dir=args.output,
        wait_interval=args.wait,
        timeout=args.timeout,
    )
    
    # 检查服务
    if not tester.check_service():
        print(Colors.red(f"错误: 无法连接到 Master 服务: {args.host}:{args.port}"))
        print("请确保服务已启动:")
        print(f"  1. 启动 Master: ./dcp_master --port {args.port}")
        print(f"  2. 启动 Worker:  ./dcp_worker --master {args.host}:{args.port}")
        sys.exit(1)
    
    # 提交任务
    job_id = tester.submit_job(config)
    
    # 等待完成
    if not tester.wait_for_completion(job_id):
        sys.exit(1)
    
    # 获取结果
    tester.get_result(job_id)
    
    print()
    print(Colors.green("测试完成!"))


if __name__ == "__main__":
    main()
