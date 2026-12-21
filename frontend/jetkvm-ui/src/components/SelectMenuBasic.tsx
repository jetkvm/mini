import clsx from "clsx";
import React, { JSX } from "react";

import { cva } from "@/cva.config";
import FieldLabel from "@components/FieldLabel";
import { controlShell } from "@components/Select";

type SelectMenuProps = Pick<
  JSX.IntrinsicElements["select"],
  "disabled" | "onChange" | "name" | "value"
> & {
  defaultSelection?: string;
  className?: string;
  options: {
    label: string;
    value: string;
    disabled?: boolean;
  }[];
  size?: keyof typeof sizes;
  direction?: "vertical" | "horizontal";
  error?: string;
  fullWidth?: boolean;
} & Partial<React.ComponentProps<typeof FieldLabel>>;

const sizes = {
  XS: "h-[24.5px] pl-3 pr-8 text-xs",
  SM: "h-[36px] pl-3 pr-8 text-[13px]",
  MD: "h-[40px] pl-4 pr-10 text-sm",
  LG: "h-[48px] pl-4 pr-10 px-5 text-base",
};

const selectMenuVariants = cva({
  variants: { size: sizes },
});

export const SelectMenuBasic = React.forwardRef<HTMLSelectElement, SelectMenuProps>(
  function SelectMenuBasic(
    {
      fullWidth,
      options,
      className,
      direction = "vertical",
      label,
      size = "MD",
      name,
      disabled,
      value,
      id,
      onChange,
    },
    ref,
  ) {
    const classes = selectMenuVariants({ size });
    return (
      <div
        className={clsx(
          direction === "vertical" ? "space-y-1" : "flex items-center gap-x-2",
          fullWidth ? "w-full" : "w-auto",
          className,
          "text-sm",
        )}
      >
        {label && <FieldLabel label={label} id={id} />}
        <select
          ref={ref}
          name={name}
          disabled={disabled}
          className={clsx(
            classes,

            controlShell,
            "block w-full cursor-pointer rounded-lg border-none py-0 focus-visible:ring-2 focus-visible:ring-accent disabled:cursor-default disabled:opacity-50",
          )}
          value={value}
          id={id}
          onChange={onChange}
        >
          {options.map(x => (
            <option key={x.value} value={x.value} disabled={x.disabled}>
              {x.label}
            </option>
          ))}
        </select>
      </div>
    );
  },
);
