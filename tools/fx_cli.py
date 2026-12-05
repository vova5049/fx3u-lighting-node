"""Run the pinned, verified fx3u-toolkit wheel without a global installation."""
import toolkit_wheel

toolkit_wheel.activate()
from fx3u.cli import main  # noqa: E402

if __name__ == "__main__":
    main()
