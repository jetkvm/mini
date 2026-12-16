import { ReactNode } from "react";

export function SettingsSectionHeader({
  title,
  description,
}: {
  title: string | ReactNode;
  description?: string | ReactNode;
}) {
  return (
    <div className="select-none">
      <h2 className="text-[15px] font-semibold text-ink md:text-sm">{title}</h2>
      {description && (
        <div className="text-[13px] text-ink-subtle md:text-[12.5px]">{description}</div>
      )}
    </div>
  );
}
