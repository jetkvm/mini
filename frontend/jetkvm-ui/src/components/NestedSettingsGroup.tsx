import { cx } from "@/cva.config";

interface NestedSettingsGroupProps {
  readonly children: React.ReactNode;
  readonly className?: string;
}

export function NestedSettingsGroup(props: NestedSettingsGroupProps) {
  const { children, className } = props;

  return (
    <div className={cx("ml-2 space-y-4 border-l-2 border-line pl-4", className)}>{children}</div>
  );
}
