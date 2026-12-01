"use client";

import Link from "next/link";
import { usePathname } from "next/navigation";

const items = [
  { href: "/devices", label: "Devices" },
  { href: "/chat", label: "Chat" },
  { href: "/settings", label: "Settings" },
];

export function BottomNav() {
  const pathname = usePathname();
  if (pathname === "/login") return null;
  return (
    <nav className="nav" aria-label="Primary">
      {items.map((item) => {
        const active = pathname === item.href || pathname.startsWith(item.href + "/");
        return (
          <Link key={item.href} href={item.href} className={active ? "active" : ""}>
            <span>{item.label}</span>
          </Link>
        );
      })}
    </nav>
  );
}
